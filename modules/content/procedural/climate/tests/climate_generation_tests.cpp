// EG5 climate generation tests: two contrasting seasonal starts on one terrain, zones with their evidence, exact
// season lengths, author-owned regions, limit diagnostics, fixed-tick replay across a region and a season boundary, and
// static inputs (EG0 fields, EG2 weights, scatter identities) that no start season or tick changes.
#include <ludus/content/procedural/climate/climate_generation.h>

#include "climate_test_profile.h"

#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/environment/scatter.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
using namespace ludus::content::procedural;
namespace math = ludus::foundation::math;
namespace terrain = ludus::content::terrain;
namespace weather = ludus::content::weather;
namespace weather_format = ludus::content::weather_format;
namespace weather_sim = ludus::gameplay::weather;
using climate_test::PROFILE_TEXT;
using climate_test::ReplaceText;
using ludus::foundation::Array;
using ludus::foundation::float32;
using ludus::foundation::int64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint64;
using weather_format::WeatherChannel;

constexpr uint32 SAMPLES = 33;
constexpr float64 SPACING_METRES = 4;
constexpr float64 HALF_EXTENT_METRES = 64;
constexpr uint32 TICKS_PER_SECOND = 60;
constexpr uint32 SEASON_TICKS = 400;
constexpr uint32 BLEND_TICKS = 40;
constexpr uint32 WINTER = 0;
constexpr uint32 SUMMER = 1;
constexpr weather::WeatherBoundsMetres DOMAIN
{
    .MinimumX = -200,
    .MinimumZ = -200,
    .MaximumX = 200,
    .MaximumZ = 200,
};

[[nodiscard]] ClimateProfile ReadProfile(std::string_view text = PROFILE_TEXT)
{
    ClimateProfile profile{};
    ClimateProfileFailure failure{};
    const ClimateProfileStatus status = TryReadClimateProfile(text, profile, failure);
    INFO(failure.Message.View());
    REQUIRE(status == ClimateProfileStatus::Success);
    return profile;
}

/// Fields of a 128 m square centred on the origin.
template <typename HeightFunction>
[[nodiscard]] EnvironmentFieldSet BuildFields(const HeightFunction& height,
                                              const EnvironmentClimateNormals* normalsOrNull = nullptr)
{
    Array<float32> elevations;
    for (uint32 row = 0; row < SAMPLES; ++row)
    {
        for (uint32 column = 0; column < SAMPLES; ++column)
        {
            const float64 x = (static_cast<float64>(column) * SPACING_METRES) - HALF_EXTENT_METRES;
            const float64 z = (static_cast<float64>(row) * SPACING_METRES) - HALF_EXTENT_METRES;
            REQUIRE(elevations.TryAdd(static_cast<float32>(height(x, z))) == true);
        }
    }
    EnvironmentTerrainSource source{};
    source.SourceRevision = 1;
    source.Grid =
    {
        .Columns = SAMPLES,
        .Rows = SAMPLES,
        .SpacingXMetres = static_cast<float32>(SPACING_METRES),
        .SpacingZMetres = static_cast<float32>(SPACING_METRES),
    };
    source.WorldOriginXMetres = -HALF_EXTENT_METRES;
    source.WorldOriginZMetres = -HALF_EXTENT_METRES;
    source.ElevationMetres = elevations.AsView();
    source.ShouldComputeDrainage = false;
    EnvironmentFieldSet fields;
    REQUIRE(TryBuildEnvironmentFieldSet({ .TerrainOrNull = &source, .ClimateNormalsOrNull = normalsOrNull }, fields) ==
            EnvironmentFieldStatus::Success);
    return fields;
}

/// A plateau 400 m high in the west, a cliff east of x = 0 and a plain at 0 m in the east.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the terrain height callback takes World X, then World Z.
[[nodiscard]] float64 ComputePlateauHeight(float64 x, float64 z)
{
    static_cast<void>(z);
    return x <= 0 ? 400 : 0;
}

[[nodiscard]] ClimateZones DeriveZones(const EnvironmentFieldSet& fields,
                                       const ClimateProfile& profile,
                                       uint32 maximumRegions = DEFAULT_CLIMATE_REGIONS,
                                       ludus::foundation::BorrowedView<const ClimateZone> pinned = {})
{
    ClimateZones zones;
    ClimateGenerationFailure failure{};
    const ClimateGenerationStatus status =
        TryDeriveClimateZones(fields,
                              profile,
                              { .DomainWorld = DOMAIN, .MaximumRegions = maximumRegions },
                              pinned,
                              zones,
                              failure);
    INFO(failure.Message.View());
    REQUIRE(status == ClimateGenerationStatus::Success);
    return zones;
}

[[nodiscard]] ClimateGenerationParameters MakeParameters(uint32 startSeason)
{
    return
    {
        .ClimateId = 1,
        .Revision = 1,
        .TicksPerSecond = TICKS_PER_SECOND,
        .DomainWorld = DOMAIN,
        .StartSeason = startSeason,
        .SeasonTicks = SEASON_TICKS,
        .BlendTicks = BLEND_TICKS,
    };
}

[[nodiscard]] GeneratedClimate Generate(const ClimateProfile& profile, const ClimateZones& zones, uint32 startSeason)
{
    GeneratedClimate climate{};
    ClimateGenerationFailure failure{};
    const ClimateGenerationStatus status =
        TryGenerateClimate(profile, zones, MakeParameters(startSeason), climate, failure);
    INFO(failure.Message.View());
    REQUIRE(status == ClimateGenerationStatus::Success);
    return climate;
}

[[nodiscard]] Array<uint8> Cook(const GeneratedClimate& climate)
{
    Array<uint8> bytes;
    REQUIRE(TryCookGeneratedClimate(climate, bytes).Status == weather::ClimateCookStatus::Success);
    return bytes;
}

[[nodiscard]] const GeneratedClimatePreset&
FindPreset(const GeneratedClimate& climate, uint32 zone, uint32 season, uint32 state)
{
    for (const GeneratedClimatePreset& preset : climate.Presets)
    {
        if (preset.Zone == zone && preset.Season == season && preset.State == state)
        {
            return preset;
        }
    }
    FAIL("missing preset");
    return climate.Presets[0];
}

[[nodiscard]] weather_sim::WeatherSimulation Mount(const Array<uint8>& bytes)
{
    weather_sim::Climate climate;
    REQUIRE(weather_sim::TryLoadClimate(bytes.AsView(), climate) == weather_format::WeatherFormatStatus::Success);
    weather_sim::WeatherSimulation simulation;
    REQUIRE(weather_sim::WeatherSimulation::TryMount(climate, TICKS_PER_SECOND, 1, simulation) ==
            weather_sim::WeatherSimulationStatus::Success);
    return simulation;
}

void Advance(weather_sim::WeatherSimulation& inoutSimulation, uint32 tickCount)
{
    StaticArray<weather_sim::WeatherEvent, weather_sim::MAX_WEATHER_EVENTS_PER_TICK> events{};
    usize eventCount = 0;
    for (uint32 tick = 0; tick < tickCount; ++tick)
    {
        REQUIRE(inoutSimulation.TryAdvance(1, events, eventCount) == weather_sim::WeatherSimulationStatus::Success);
    }
}

[[nodiscard]] weather_sim::WeatherConditions
SampleConditions(const weather_sim::WeatherSimulation& simulation, float64 x, float64 z)
{
    weather_sim::WeatherSample sample;
    REQUIRE(simulation.TrySample(x, z, sample) == weather_sim::WeatherSimulationStatus::Success);
    return weather_sim::ConvertWeatherChannels(sample.Channels);
}

TEST_CASE("Two seasonal starts on one terrain share presets and differ in schedule", "[content][procedural][climate]")
{
    const ClimateProfile profile = ReadProfile();
    const EnvironmentFieldSet fields = BuildFields(ComputePlateauHeight);
    const ClimateZones zones = DeriveZones(fields, profile);
    REQUIRE(zones.GetSize() == 3);
    CHECK(zones[0].Key == 0);
    // The plateau and the plain are the two contrasting areas; the names say which property sets them apart.
    CHECK(zones[1].Key == 1);
    CHECK(zones[2].Key == 2);
    const usize high = zones[1].Name.GetView() == "High ground" ? 1 : 2;
    const usize low = high == 1 ? 2 : 1;
    CHECK(zones[high].Name.GetView() == "High ground");
    CHECK(zones[low].Name.GetView() == "Low ground");
    // The shaded cliff face joins the plateau's region, so its mean lies a little below the plateau.
    const float64 height = zones[high].HeightMetres;
    CHECK(height > 350);
    CHECK(height <= 400);
    CHECK(zones[low].HeightMetres == Catch::Approx(0).margin(30));
    CHECK(zones[high].BoundsWorld.MinimumX == -64);
    CHECK(zones[high].BoundsWorld.MinimumZ == -64);
    CHECK(zones[high].BoundsWorld.MaximumZ == 64);
    CHECK(zones[high].FeatherMetres > 0);

    const GeneratedClimate winter = Generate(profile, zones, WINTER);
    const GeneratedClimate summer = Generate(profile, zones, SUMMER);
    REQUIRE(winter.Presets.GetSize() == 12);
    REQUIRE(summer.Presets.GetSize() == winter.Presets.GetSize());
    for (usize i = 0; i < winter.Presets.GetSize(); ++i)
    {
        CHECK(winter.Presets[i].Source.Id == summer.Presets[i].Source.Id);
        CHECK(IsGeneratedClimateId(winter.Presets[i].Source.Id) == true);
        CHECK(winter.Presets[i].Source.TemperatureCelsius == summer.Presets[i].Source.TemperatureCelsius);
        CHECK(winter.Presets[i].Name.GetView() == summer.Presets[i].Name.GetView());
    }
    const uint32 highZone = static_cast<uint32>(high);
    const GeneratedClimatePreset& cold = FindPreset(winter, highZone, WINTER, 0);
    CHECK(cold.Name.GetView() == "Winter · Cold · High ground");
    CHECK(cold.NormalTemperatureCelsius == -12);
    CHECK(cold.HeightTemperatureCelsius == Catch::Approx(-0.0065 * height));
    CHECK(cold.ExposureTemperatureCelsius == Catch::Approx(6 * zones[high].ExposureDeparture));
    CHECK(cold.Source.TemperatureCelsius ==
          Catch::Approx(-12 + cold.HeightTemperatureCelsius + cold.ExposureTemperatureCelsius).margin(0.0051));
    // Wind from the north moves air south (+Z); the profile adds 40% per kilometre.
    CHECK(cold.Source.GroundWindWorld.X == Catch::Approx(0).margin(1e-9));
    CHECK(cold.Source.GroundWindWorld.Z == Catch::Approx(4 * (1 + (0.0004 * height))).margin(0.0051));
    // Wind from the west moves air east (+X).
    const GeneratedClimatePreset& storm = FindPreset(winter, highZone, SUMMER, 1);
    CHECK(storm.Source.GroundWindWorld.X == Catch::Approx(9 * (1 + (0.0004 * height))).margin(0.0051));
    CHECK(storm.Source.GroundWindWorld.Z == Catch::Approx(0).margin(1e-9));
    CHECK(storm.Source.PrecipitationMillimetresPerHour == Catch::Approx(10 * (1 + (0.0005 * height))).margin(0.0051));

    // Each schedule is one year from its start season; states fill a season exactly in their shares (3:1 and 1:1).
    REQUIRE(winter.Schedules.GetSize() == 3);
    CHECK(winter.DefaultScheduleId == winter.Schedules[0].Id);
    REQUIRE(winter.Schedules[0].EntryCount == 4);
    const StaticArray<uint32, 4> winterLengths = {300, 100, 200, 200};
    for (usize i = 0; i < 4; ++i)
    {
        const weather::WeatherScheduleEntrySource& entry = winter.Entries[winter.Schedules[0].FirstEntry + i];
        CHECK(entry.HoldTicks + entry.BlendTicks == winterLengths[i]);
        CHECK(entry.BlendTicks == BLEND_TICKS);
        CHECK(entry.PresetId == GetGeneratedClimatePresetId(0, static_cast<uint32>(i / 2), static_cast<uint32>(i % 2)));
    }
    CHECK(summer.Entries[0].PresetId == GetGeneratedClimatePresetId(0, SUMMER, 0));
    CHECK(summer.Entries[2].PresetId == GetGeneratedClimatePresetId(0, WINTER, 0));

    const weather_sim::WeatherSimulation winterPlay = Mount(Cook(winter));
    const weather_sim::WeatherSimulation summerPlay = Mount(Cook(summer));
    CHECK(SampleConditions(winterPlay, 150, 150).TemperatureCelsius < -8);
    CHECK(SampleConditions(summerPlay, 150, 150).TemperatureCelsius > 20);
}

TEST_CASE("Generation is repeatable and names the assumptions it makes", "[content][procedural][climate]")
{
    ClimateProfile profile = ReadProfile();
    const EnvironmentFieldSet fields = BuildFields(ComputePlateauHeight);
    const GeneratedClimate first = Generate(profile, DeriveZones(fields, profile), WINTER);
    const GeneratedClimate second = Generate(profile, DeriveZones(fields, profile), WINTER);
    const Array<uint8> firstBytes = Cook(first);
    const Array<uint8> secondBytes = Cook(second);
    REQUIRE(firstBytes.GetSize() == secondBytes.GetSize());
    bool isEqual = true;
    for (usize i = 0; i < firstBytes.GetSize(); ++i)
    {
        isEqual = isEqual == true && firstBytes[i] == secondBytes[i];
    }
    CHECK(isEqual == true);

    REQUIRE(first.Assumptions.GetSize() == 5);
    CHECK(first.Assumptions[0] == ClimateAssumption::SeasonalNormals);
    CHECK(first.Assumptions[1] == ClimateAssumption::TerrainResponse);
    CHECK(first.Assumptions[2] == ClimateAssumption::EqualSeasons);
    CHECK(first.Assumptions[3] == ClimateAssumption::UniformMoisture);
    CHECK(first.Assumptions[4] == ClimateAssumption::ReferenceSun);
    for (usize i = 0; i < CLIMATE_ASSUMPTION_COUNT; ++i)
    {
        CHECK(GetClimateAssumptionText(static_cast<ClimateAssumption>(i)).empty() == false);
    }

    // A sourced profile without terrain states only what remains assumed.
    REQUIRE(profile.NormalsSource.TryAssign("Valley station, 1991-2020") == ludus::foundation::StringStatus::Ok);
    REQUIRE(profile.TerrainResponseSource.TryAssign("Slope transect") == ludus::foundation::StringStatus::Ok);
    const ClimateZones everywhere = DeriveZones(EnvironmentFieldSet{}, profile);
    REQUIRE(everywhere.GetSize() == 1);
    CHECK(everywhere[0].HasTerrainEvidence == false);
    const GeneratedClimate plain = Generate(profile, everywhere, SUMMER);
    CHECK(plain.Regions.IsEmpty() == true);
    CHECK(FindPreset(plain, 0, SUMMER, 0).Source.TemperatureCelsius == 22);
    REQUIRE(plain.Assumptions.GetSize() == 2);
    CHECK(plain.Assumptions[0] == ClimateAssumption::NoTerrain);
    CHECK(plain.Assumptions[1] == ClimateAssumption::EqualSeasons);
}

TEST_CASE("Zones follow exposure, stay absent on flat ground and keep author bounds", "[content][procedural][climate]")
{
    const ClimateProfile profile = ReadProfile();
    const EnvironmentFieldSet flat = BuildFields([](float64, float64) { return 50.0; });
    CHECK(DeriveZones(flat, profile).GetSize() == 1);

    // A ridge along the X axis: its south side faces the default southern sun and its north side is shaded.
    const EnvironmentFieldSet ridge = BuildFields([](float64, float64 z) { return 32 - (math::Abs(z) * 0.5); });
    const ClimateZones sides = DeriveZones(ridge, profile);
    REQUIRE(sides.GetSize() == 3);
    bool hasSunlit = false;
    bool hasShaded = false;
    for (usize i = 1; i < sides.GetSize(); ++i)
    {
        const bool isSunlit = sides[i].Name.GetView() == "Sunlit ground";
        hasSunlit = hasSunlit == true || isSunlit == true;
        hasShaded = hasShaded == true || sides[i].Name.GetView() == "Shaded ground";
        CHECK((sides[i].ExposureDeparture > 0) == isSunlit);
        CHECK((sides[i].BoundsWorld.MinimumZ >= 0) == isSunlit);
    }
    CHECK(hasSunlit == true);
    CHECK(hasShaded == true);

    // The author's bounds stay; only the evidence is measured again and the next region avoids them.
    ClimateZone pinned{};
    pinned.Key = 2;
    REQUIRE(pinned.Name.TryAssign("Author valley") == ludus::foundation::StringStatus::Ok);
    pinned.BoundsWorld = { .MinimumX = -60, .MinimumZ = -60, .MaximumX = -20, .MaximumZ = 60 };
    pinned.FeatherMetres = 5;
    const EnvironmentFieldSet plateau = BuildFields(ComputePlateauHeight);
    const ClimateZones zones = DeriveZones(plateau, profile, 2, {&pinned, 1});
    REQUIRE(zones.GetSize() == 3);
    CHECK(zones[1].Key == 2);
    CHECK(zones[1].Name.GetView() == "Author valley");
    CHECK(zones[1].BoundsWorld.MaximumX == -20);
    CHECK(zones[1].FeatherMetres == 5);
    CHECK(zones[1].HeightMetres == Catch::Approx(400));
    CHECK(zones[2].Key == 1);
    CHECK((zones[2].BoundsWorld.MinimumX >= -20 || zones[2].BoundsWorld.MaximumX <= -60) == true);
}

TEST_CASE("A profile beyond the weather format names the record, the limit and a repair",
          "[content][procedural][climate]")
{
    const EnvironmentFieldSet fields = BuildFields(ComputePlateauHeight);
    GeneratedClimate climate{};
    climate.DefaultScheduleId = 7;
    ClimateGenerationFailure failure{};

    const climate_test::ProfileText hotText = ReplaceText(PROFILE_TEXT, "\"temperature\": 22", "\"temperature\": 140");
    const ClimateProfile hot = ReadProfile(hotText.GetView());
    REQUIRE(TryGenerateClimate(hot, DeriveZones(fields, hot), MakeParameters(WINTER), climate, failure) ==
            ClimateGenerationStatus::ValueOutOfRange);
    CHECK(failure.HasRecord == true);
    CHECK(failure.Season == SUMMER);
    CHECK(failure.State == 0);
    CHECK(failure.Channel == WeatherChannel::Temperature);
    CHECK(failure.Message.View().find("Summer · Warm") != std::string_view::npos);
    CHECK(failure.Message.View().find("-100 to 100 °C") != std::string_view::npos);
    CHECK(failure.Repair.View().find("The profile states 140 °C") != std::string_view::npos);

    // Eight seasons of two states need 48 presets with two regions, and fit with one.
    ClimateProfile crowded = ReadProfile();
    for (uint32 i = 2; i < MAX_CLIMATE_PROFILE_SEASONS; ++i)
    {
        ClimateSeason season = crowded.Seasons[i % 2];
        const char letter = static_cast<char>('A' + i);
        REQUIRE(season.Name.TryAssign({&letter, 1}) == ludus::foundation::StringStatus::Ok);
        REQUIRE(crowded.Seasons.TryAdd(season) == true);
    }
    REQUIRE(TryGenerateClimate(crowded, DeriveZones(fields, crowded), MakeParameters(WINTER), climate, failure) ==
            ClimateGenerationStatus::LimitExceeded);
    CHECK(failure.HasRecord == false);
    CHECK(failure.Required == 48);
    CHECK(failure.Limit == weather_format::MAX_WEATHER_PRESETS);
    CHECK(failure.Repair.View() == "Set the region limit to 1 or less, or reduce the profile to 10 states.");
    CHECK(climate.DefaultScheduleId == 7);
    CHECK(TryGenerateClimate(crowded, DeriveZones(fields, crowded, 1), MakeParameters(WINTER), climate, failure) ==
          ClimateGenerationStatus::Success);
    CHECK(failure.Message.View().empty() == true);

    ClimateGenerationParameters parameters = MakeParameters(WINTER);
    parameters.BlendTicks = 101;
    const ClimateProfile profile = ReadProfile();
    REQUIRE(TryGenerateClimate(profile, DeriveZones(fields, profile), parameters, climate, failure) ==
            ClimateGenerationStatus::InvalidArgument);
    CHECK(failure.Message.View() == "\"Snow\" in Winter lasts 100 ticks, shorter than the transition of 101 ticks.");
    parameters = MakeParameters(2);
    CHECK(TryGenerateClimate(profile, DeriveZones(fields, profile), parameters, climate, failure) ==
          ClimateGenerationStatus::InvalidArgument);
}

TEST_CASE("Invalid zone parameters keep the output and state the repair", "[content][procedural][climate]")
{
    const ClimateProfile profile = ReadProfile();
    const EnvironmentFieldSet fields = BuildFields(ComputePlateauHeight);
    ClimateZones zones;
    ClimateGenerationFailure failure{};
    const StaticArray<ClimateZoneParameters, 3> invalid = {
        ClimateZoneParameters{ .DomainWorld = DOMAIN, .MaximumRegions = weather_format::MAX_WEATHER_REGIONS + 1 },
        ClimateZoneParameters{ .DomainWorld = DOMAIN, .ContrastCelsius = std::numeric_limits<float64>::quiet_NaN() },
        ClimateZoneParameters{ .DomainWorld = {} },
    };
    for (const ClimateZoneParameters& parameters : invalid)
    {
        CHECK(TryDeriveClimateZones(fields, profile, parameters, {}, zones, failure) ==
              ClimateGenerationStatus::InvalidArgument);
        CHECK(failure.Repair.View().empty() == false);
    }
    ClimateZone outside{};
    outside.Key = 1;
    outside.BoundsWorld = { .MinimumX = 0, .MinimumZ = 0, .MaximumX = 900, .MaximumZ = 10 };
    CHECK(TryDeriveClimateZones(fields, profile, { .DomainWorld = DOMAIN }, {&outside, 1}, zones, failure) ==
          ClimateGenerationStatus::InvalidArgument);
    CHECK(zones.IsEmpty() == true);
}

TEST_CASE("Generated climates replay across region and season boundaries", "[content][procedural][climate]")
{
    const ClimateProfile profile = ReadProfile();
    const ClimateZones zones = DeriveZones(BuildFields(ComputePlateauHeight), profile);
    const GeneratedClimate climate = Generate(profile, zones, WINTER);
    const Array<uint8> bytes = Cook(climate);
    weather_sim::WeatherSimulation simulation = Mount(bytes);

    const usize high = zones[1].Name.GetView() == "High ground" ? 1 : 2;
    const float64 plateauX = (zones[high].BoundsWorld.MinimumX + zones[high].BoundsWorld.MaximumX) * 0.5;
    const float64 plateauWinter = FindPreset(climate, static_cast<uint32>(high), WINTER, 0).Source.TemperatureCelsius;
    const float64 surroundingWinter = FindPreset(climate, 0, WINTER, 0).Source.TemperatureCelsius;
    CHECK(SampleConditions(simulation, plateauX, 0).TemperatureCelsius == Catch::Approx(plateauWinter));
    CHECK(SampleConditions(simulation, -150, 0).TemperatureCelsius == Catch::Approx(surroundingWinter));
    // Inside the feather the region blends with its surroundings.
    const float64 edge =
        SampleConditions(simulation, zones[high].BoundsWorld.MinimumX + (zones[high].FeatherMetres * 0.5), 0)
            .TemperatureCelsius;
    CHECK(edge > plateauWinter);
    CHECK(edge < surroundingWinter);

    // The last tick before the season boundary still blends; the boundary itself is the pure first summer state.
    Advance(simulation, SEASON_TICKS - 1);
    Array<uint8> saved;
    REQUIRE(simulation.TrySaveState(saved) == weather_sim::WeatherSimulationStatus::Success);
    const float64 summerTemperature = FindPreset(climate, 0, SUMMER, 0).Source.TemperatureCelsius;
    CHECK(SampleConditions(simulation, -150, 0).TemperatureCelsius < summerTemperature);
    Advance(simulation, 1);
    CHECK(SampleConditions(simulation, -150, 0).TemperatureCelsius == Catch::Approx(summerTemperature));

    // A year later the cycle repeats, and a restored session reaches the same state.
    Advance(simulation, SEASON_TICKS);
    CHECK(SampleConditions(simulation, -150, 0).TemperatureCelsius == Catch::Approx(surroundingWinter));
    weather_sim::WeatherSimulation restored = Mount(bytes);
    REQUIRE(restored.TryLoadState(saved.AsView()) == weather_sim::WeatherSimulationStatus::Success);
    Advance(restored, SEASON_TICKS + 1);
    CHECK(restored.GetTick() == simulation.GetTick());
    CHECK(restored.GetState().NextEventOrdinal == simulation.GetState().NextEventOrdinal);
    CHECK(SampleConditions(restored, plateauX, 0).TemperatureCelsius ==
          SampleConditions(simulation, plateauX, 0).TemperatureCelsius);
    simulation.ResetToAuthoredBaseline();
    CHECK(SampleConditions(simulation, -150, 0).TemperatureCelsius == Catch::Approx(surroundingWinter));
}

/// Identities of the scattered placements that stand in a mild biome, in kernel order.
[[nodiscard]] Array<uint64> CollectMildPlacements(const EnvironmentFieldSet& fields)
{
    BiomeDefinition mild{};
    REQUIRE(mild.Id.TryAssign("biome.mild") == ludus::foundation::StringStatus::Ok);
    mild.TransitionWidthMetres = 8;
    BiomeSuitabilityCurve curve{};
    curve.Channel = EnvironmentFieldChannel::ClimateTemperatureNormal;
    curve.Units = BiomeCurveUnits::DegreesCelsius;
    // The yearly mean is about 4 degrees in the surroundings and colder on the plateau.
    REQUIRE(curve.Points.TryAdd({3, 0}) == true);
    REQUIRE(curve.Points.TryAdd({4, 1}) == true);
    REQUIRE(mild.Suitability.TryAdd(curve) == true);
    BiomeClassificationRecipe recipe;
    REQUIRE(recipe.Id.TryAssign("recipe.climate") == ludus::foundation::StringStatus::Ok);
    BiomeClassifier classifier;
    BiomeDiagnostics diagnostics;
    REQUIRE(TryCreateBiomeClassifier({&mild, 1}, recipe, classifier, diagnostics) == BiomeStatus::Success);
    BiomeClassification classification;
    BiomeClassificationFailure failure{};
    REQUIRE(classifier.TryClassify(fields, fields.GetGridRegion(), classification, failure) ==
            BiomeClassificationStatus::Success);

    const StaticArray<ScatterVariant, 1> variants = {ScatterVariant{ .ExclusionRadius = 1 }};
    ScatterLayer layer{};
    layer.Id = 1;
    layer.CellSize = 2;
    layer.Variants = variants;
    ScatterRecipe scatter{};
    scatter.Room = 1;
    scatter.Region = { .MinimumX = 0, .MinimumY = 0, .MaximumX = 32, .MaximumY = 32 };
    scatter.Layers = {&layer, 1};
    ScatterKeys keys{};
    REQUIRE(TryMakeScatterKeys(3463, { .Placement = 1, .Variant = 2, .Transform = 3 }, keys) == ScatterStatus::Success);
    ScatterCellRange cells{};
    REQUIRE(TryGetScatterCells(scatter, 0, cells) == ScatterStatus::Success);
    StaticArray<ScatterPlacement, 256> placements{};
    usize count = 0;
    REQUIRE(TryGenerateScatter(scatter, keys, 0, cells, placements, count) == ScatterStatus::Success);
    Array<uint64> identities;
    for (usize i = 0; i < count; ++i)
    {
        BiomeSampleWeights weights{};
        REQUIRE(classification.TryGetSample({placements[i].LatticeX, placements[i].LatticeY}, weights) == true);
        if (weights.IsUncovered() == false)
        {
            REQUIRE(identities.TryAdd(PackScatterScope(placements[i].Identity)) == true);
        }
    }
    return identities;
}

[[nodiscard]] EnvironmentClimateNormals ComputeNormals(const Array<uint8>& bytes)
{
    EnvironmentClimateNormals normals;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(bytes.AsView(), 0, "climate.generated", normals) ==
            EnvironmentFieldStatus::Success);
    return normals;
}

TEST_CASE("Static placement identities ignore the start season and the tick", "[content][procedural][climate]")
{
    const ClimateProfile profile = ReadProfile();
    const EnvironmentFieldSet terrainFields = BuildFields(ComputePlateauHeight);
    const ClimateZones zones = DeriveZones(terrainFields, profile);
    const Array<uint8> winter = Cook(Generate(profile, zones, WINTER));
    const Array<uint8> summer = Cook(Generate(profile, zones, SUMMER));

    // Both schedules are one full year, so their long-term normals agree whatever season begins.
    const EnvironmentClimateNormals winterNormals = ComputeNormals(winter);
    const EnvironmentClimateNormals summerNormals = ComputeNormals(summer);
    CHECK(winterNormals.DefaultNormals.TemperatureCelsius == summerNormals.DefaultNormals.TemperatureCelsius);
    REQUIRE(winterNormals.Regions.GetSize() == 2);
    CHECK(winterNormals.Regions[0].Normals.TemperatureCelsius == summerNormals.Regions[0].Normals.TemperatureCelsius);

    const Array<uint64> placements = CollectMildPlacements(BuildFields(ComputePlateauHeight, &winterNormals));
    CHECK(placements.GetSize() > 10);
    CHECK(placements.GetSize() < 200);
    CHECK((placements == CollectMildPlacements(BuildFields(ComputePlateauHeight, &summerNormals))) == true);

    // Play advances the weather only: the climate bytes, their normals and the terrain fields stay as they were.
    weather_sim::WeatherSimulation simulation = Mount(winter);
    Advance(simulation, SEASON_TICKS);
    const EnvironmentClimateNormals after = ComputeNormals(winter);
    CHECK((placements == CollectMildPlacements(BuildFields(ComputePlateauHeight, &after))) == true);
    CHECK((BuildFields(ComputePlateauHeight).GetStaticCacheKey() == terrainFields.GetStaticCacheKey()) == true);
}
} // namespace
