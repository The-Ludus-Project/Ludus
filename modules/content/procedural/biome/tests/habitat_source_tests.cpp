// WB08 habitat sources: canonical round trips, authoring order, read failures that name the property, and validation
// findings that name the entry and a next step.
#include <ludus/content/procedural/biome/habitat_plan.h>
#include <ludus/content/procedural/biome/habitat_recipe.h>

#include <test_files.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <string_view>

namespace
{
using namespace ludus::content::procedural;
using ludus::foundation::Array;
using ludus::foundation::String;
using ludus::foundation::StringStatus;
using ludus::foundation::uint64;
using ludus::foundation::uint8;
using ludus::foundation::usize;

/// Index of the deer profile and its thicket rule in the fixture.
constexpr usize DEER = 0;
constexpr usize THICKET = 1;

String ReadFixture()
{
    String text;
    REQUIRE(ludus::test_support::ReadFile(LUDUS_BIOME_FIXTURES_DIR "/valley.habitat.json", text) == true);
    return text;
}

HabitatRecipe Read(std::string_view text)
{
    HabitatRecipe recipe;
    BiomeSourceReport report{};
    const BiomeStatus status = TryReadHabitatRecipeSource(text, recipe, report);
    INFO(report.Failure.Property.GetView());
    INFO(report.Failure.Message.View());
    REQUIRE(status == BiomeStatus::Success);
    return recipe;
}

HabitatRecipe ReadFixtureRecipe()
{
    const String text = ReadFixture();
    return Read(text.GetView());
}

Array<uint8> Write(const HabitatRecipe& recipe)
{
    Array<uint8> bytes;
    REQUIRE(TryWriteHabitatRecipeSource(recipe, bytes) == BiomeStatus::Success);
    return bytes;
}

std::string_view GetText(const Array<uint8>& bytes)
{
    return {reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()};
}

/// The fixture with its first occurrence of one text replaced.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the text to find, then its replacement.
String Replace(std::string_view before, std::string_view after)
{
    const String source = ReadFixture();
    const std::string_view text = source.GetView();
    const usize position = text.find(before);
    REQUIRE(position != std::string_view::npos);
    String result;
    REQUIRE(result.TryAppend(text.substr(0, position)) == StringStatus::Ok);
    REQUIRE(result.TryAppend(after) == StringStatus::Ok);
    REQUIRE(result.TryAppend(text.substr(position + before.size())) == StringStatus::Ok);
    return result;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the text, its replacement, then the property.
void RequireReadFailure(std::string_view before, std::string_view after, std::string_view property)
{
    const String text = Replace(before, after);
    HabitatRecipe recipe;
    recipe.Seed = 99;
    BiomeSourceReport report{};
    CHECK(TryReadHabitatRecipeSource(text.GetView(), recipe, report) == BiomeStatus::InvalidSource);
    INFO(report.Failure.Message.View());
    CHECK(report.Failure.Property.GetView() == property);
    CHECK(report.Failure.Message.View().empty() == false);
    CHECK(recipe.Seed == 99);
}

template <typename EditType>
void RequireFinding(EditType edit, std::string_view property)
{
    HabitatRecipe recipe = ReadFixtureRecipe();
    edit(recipe);
    BiomeDiagnostics diagnostics;
    REQUIRE(ValidateHabitatRecipe(recipe, diagnostics) == BiomeStatus::Success);
    bool isFound = false;
    String listed;
    for (const BiomeDiagnostic& item : diagnostics.Items)
    {
        isFound = isFound == true || item.Property.GetView() == property;
        REQUIRE(listed.TryAppend(item.Property.GetView()) == StringStatus::Ok);
        REQUIRE(listed.TryAppend(" ") == StringStatus::Ok);
        CHECK(item.Message.View().empty() == false);
        CHECK(item.Repair.Description.View().empty() == false);
    }
    INFO("expected " << property << " in " << listed.GetView());
    CHECK(isFound == true);
    HabitatPlanner planner;
    CHECK(TryCreateHabitatPlanner(recipe, planner, diagnostics) == BiomeStatus::InvalidSource);
    CHECK(planner.GetRecipe().Id.IsEmpty() == true);
}
} // namespace

TEST_CASE("A habitat recipe round-trips through its canonical source", "[biome][habitat][source]")
{
    const HabitatRecipe recipe = ReadFixtureRecipe();
    BiomeDiagnostics diagnostics;
    REQUIRE(ValidateHabitatRecipe(recipe, diagnostics) == BiomeStatus::Success);
    INFO((diagnostics.Items.IsEmpty() == false ? diagnostics.Items[0].Message.View() : std::string_view{}));
    REQUIRE(diagnostics.Items.IsEmpty() == true);
    CHECK(recipe.HasDrainageWater == true);
    CHECK(recipe.AuthoredSites[0].HasCapacity == true);
    CHECK(recipe.RemovedSites.GetSize() == 2);
    CHECK(IsHabitatWaterUsed(recipe) == true);

    const Array<uint8> bytes = Write(recipe);
    const HabitatRecipe reread = Read(GetText(bytes));
    CHECK(GetText(Write(reread)) == GetText(bytes));
    // The fixture is itself canonical, so an author who formats it sees no change.
    const String fixture = ReadFixture();
    CHECK(GetText(bytes) == fixture.GetView());
    HabitatPlanner planner;
    HabitatPlanner rereadPlanner;
    REQUIRE(TryCreateHabitatPlanner(recipe, planner, diagnostics) == BiomeStatus::Success);
    REQUIRE(TryCreateHabitatPlanner(reread, rereadPlanner, diagnostics) == BiomeStatus::Success);
    CHECK(planner.GetDigest() == rereadPlanner.GetDigest());

    // Sets may be written in any order; a name and revision do not change the plan, and a seed does.
    HabitatRecipe reordered = recipe;
    const HabitatSpecies first = reordered.Species[0];
    reordered.Species[0] = reordered.Species[1];
    reordered.Species[1] = first;
    const HabitatSiteRule rule = reordered.Species[1].Sites[0];
    reordered.Species[1].Sites[0] = reordered.Species[1].Sites[1];
    reordered.Species[1].Sites[1] = rule;
    const uint64 key = reordered.RemovedSites[0];
    reordered.RemovedSites[0] = reordered.RemovedSites[1];
    reordered.RemovedSites[1] = key;
    CHECK(GetText(Write(reordered)) == GetText(bytes));
    reordered.Revision = 12;
    reordered.Species[0].DisplayName = {};
    REQUIRE(TryCreateHabitatPlanner(reordered, rereadPlanner, diagnostics) == BiomeStatus::Success);
    CHECK(planner.GetDigest() == rereadPlanner.GetDigest());
    reordered.Seed = 8;
    REQUIRE(TryCreateHabitatPlanner(reordered, rereadPlanner, diagnostics) == BiomeStatus::Success);
    CHECK(planner.GetDigest() != rereadPlanner.GetDigest());
}

TEST_CASE("Malformed habitat sources name the property", "[biome][habitat][source]")
{
    RequireReadFailure("\"schema\": 1", "\"schema\": 2", "schema");
    RequireReadFailure("\"seed\": 7", "\"seeds\": 7", "seeds");
    RequireReadFailure("\"kind\": \"feeding\"", "\"kind\": \"grazing\"", "species[0].sites[0].kind");
    RequireReadFailure("\"terrain.slope\"", "\"terrain.steepness\"", "species[0].suitability[0].field");
    RequireReadFailure("\"spring\"", "\"monsoon\"", "species[0].sites[0].seasons[0]");
    RequireReadFailure("00000000000000ff", "FF", "removed_sites[1]");
    HabitatRecipe recipe;
    BiomeSourceReport report{};
    CHECK(TryReadHabitatRecipeSource("{", recipe, report) == BiomeStatus::InvalidSource);
}

TEST_CASE("Habitat validation names the entry and a next step", "[biome][habitat][source]")
{
    RequireFinding([](HabitatRecipe& outRecipe) { outRecipe.SampleStride = 0; }, "sample_stride");
    RequireFinding([](HabitatRecipe& outRecipe) { outRecipe.Species[DEER].MinimumSuitability = 0; },
                   "species[deer].minimum_suitability");
    RequireFinding([](HabitatRecipe& outRecipe) { outRecipe.Species[DEER].Sites[THICKET].RadiusMetres = -1; },
                   "species[deer].sites[thicket].radius_metres");
    RequireFinding([](HabitatRecipe& outRecipe) { outRecipe.Species[DEER].Movement.MaximumSlopeDegrees = 90; },
                   "species[deer].movement.maximum_slope_degrees");
    RequireFinding([](HabitatRecipe& outRecipe) { outRecipe.Species[DEER].Sites.RemoveLast(); },
                   "species[deer].corridors[spring_climb].from");
    RequireFinding(
        [](HabitatRecipe& outRecipe) { outRecipe.Species[DEER].Sites[THICKET].Kind = HabitatSiteKind::Feeding; },
        "species[deer].sites");
    RequireFinding(
        [](HabitatRecipe& outRecipe) {
            outRecipe.Species[DEER].Suitability.Curves[0].Curve.Units = BiomeCurveUnits::Metres;
        },
        "species[deer].suitability[terrain.slope].units");
    RequireFinding(
        [](HabitatRecipe& outRecipe) {
            outRecipe.AuthoredSites[0].XMetres = outRecipe.NoSpawn[0].MinimumXMetres;
            outRecipe.AuthoredSites[0].ZMetres = outRecipe.NoSpawn[0].MinimumZMetres;
        },
        "authored_sites[old_oak].position_metres");
    RequireFinding(
        [](HabitatRecipe& outRecipe) {
            outRecipe.Barriers[0].Points[0].XMetres = std::numeric_limits<ludus::foundation::float64>::quiet_NaN();
        },
        "barriers[motorway].points_metres");
    RequireFinding([](HabitatRecipe& outRecipe) { outRecipe.NoSpawn[0].MaximumXMetres = -1000; },
                   "no_spawn[village].maximum_metres");
    RequireFinding([](HabitatRecipe& outRecipe) { outRecipe.RemovedSites[0] = outRecipe.RemovedSites[1]; },
                   "removed_sites[00000000000000ff]");
}

TEST_CASE("Habitat site keys have one spelling", "[biome][habitat][source]")
{
    const HabitatSiteKeyText text = GetHabitatSiteKeyText(0x0123456789ABCDEFULL);
    CHECK(text.GetView() == "0123456789abcdef");
    uint64 key = 5;
    CHECK(TryParseHabitatSiteKey(text.GetView(), key) == true);
    CHECK(key == 0x0123456789ABCDEFULL);
    CHECK(TryParseHabitatSiteKey("0123456789ABCDEF", key) == false);
    CHECK(TryParseHabitatSiteKey("0123", key) == false);
    CHECK(key == 0x0123456789ABCDEFULL);
}
