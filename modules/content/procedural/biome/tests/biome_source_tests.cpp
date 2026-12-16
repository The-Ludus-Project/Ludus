// EG1 biome sources: canonical round trips of two contrasting definitions, one library bound to two projects with
// different palettes and catalogs, schema-1 upgrade and read failures that name the property.
#include <ludus/content/procedural/biome/biome_source.h>

#include <test_files.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace
{
using namespace ludus::content::procedural;
using ludus::foundation::Array;
using ludus::foundation::float64;
using ludus::foundation::String;
using ludus::foundation::uint8;
using ludus::foundation::usize;

constexpr std::string_view FIXTURES = LUDUS_BIOME_FIXTURES_DIR;

String ReadFixture(std::string_view relative)
{
    String path;
    REQUIRE(path.TryAppend(FIXTURES) == ludus::foundation::StringStatus::Ok);
    REQUIRE(path.TryAppend("/") == ludus::foundation::StringStatus::Ok);
    REQUIRE(path.TryAppend(relative) == ludus::foundation::StringStatus::Ok);
    String text;
    REQUIRE(ludus::test_support::ReadFile(path.GetView(), text) == true);
    return text;
}

BiomeDefinition ReadDefinition(std::string_view text, BiomeSourceReport& outReport)
{
    BiomeDefinition definition{};
    const BiomeStatus status = TryReadBiomeDefinitionSource(text, definition, outReport);
    INFO(outReport.Failure.Property.GetView());
    INFO(outReport.Failure.Message.View());
    REQUIRE(status == BiomeStatus::Success);
    return definition;
}

BiomeDefinition ReadDefinitionFixture(std::string_view relative)
{
    const String text = ReadFixture(relative);
    BiomeSourceReport report{};
    return ReadDefinition(text.GetView(), report);
}

std::string_view GetText(const Array<uint8>& bytes)
{
    return {reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()};
}

Array<uint8> WriteDefinition(const BiomeDefinition& definition)
{
    Array<uint8> bytes;
    REQUIRE(TryWriteBiomeDefinitionSource(definition, bytes) == BiomeStatus::Success);
    return bytes;
}

struct Project final
{
    BiomePalette Palette;
    Array<BiomeAssetRecord> Inventory;
};

Project ReadProject(std::string_view name)
{
    Project project;
    String relative;
    REQUIRE(relative.TryAppend(name) == ludus::foundation::StringStatus::Ok);
    REQUIRE(relative.TryAppend("/environment.biomepalette.json") == ludus::foundation::StringStatus::Ok);
    BiomeSourceReport report{};
    const String palette = ReadFixture(relative.GetView());
    REQUIRE(TryReadBiomePaletteSource(palette.GetView(), project.Palette, report) == BiomeStatus::Success);
    String catalogPath;
    REQUIRE(catalogPath.TryAppend(name) == ludus::foundation::StringStatus::Ok);
    REQUIRE(catalogPath.TryAppend("/assets/catalog.json") == ludus::foundation::StringStatus::Ok);
    const String catalog = ReadFixture(catalogPath.GetView());
    REQUIRE(TryReadBiomeAssetInventory(catalog.GetView(), project.Inventory, report) == BiomeStatus::Success);
    return project;
}

const BiomePaletteBinding& FindBinding(const BiomePalette& palette, std::string_view biome, std::string_view slot)
{
    for (const BiomePaletteBinding& binding : palette.Bindings)
    {
        if (binding.Biome.GetView() == biome && binding.Slot.GetView() == slot)
        {
            return binding;
        }
    }
    FAIL("binding not found");
    return palette.Bindings[0];
}
} // namespace

TEST_CASE("Two contrasting biome definitions round-trip through the canonical source", "[biome][source]")
{
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(ReadDefinitionFixture("dry_upland.biome.json")));
    REQUIRE(library.TryAdd(ReadDefinitionFixture("temperate_lowland.biome.json")));
    BiomeDiagnostics diagnostics;
    REQUIRE(ValidateBiomeLibrary({library.GetData(), library.GetSize()}, diagnostics) == BiomeStatus::Success);
    REQUIRE(diagnostics.Items.IsEmpty() == true);
    REQUIRE(ComputeBiomeDefinitionDigest(library[0]) != ComputeBiomeDefinitionDigest(library[1]));

    for (const BiomeDefinition& definition : library)
    {
        const Array<uint8> bytes = WriteDefinition(definition);
        BiomeSourceReport report{};
        const BiomeDefinition reread = ReadDefinition(GetText(bytes), report);
        REQUIRE(report.WasUpgraded == false);
        REQUIRE(ComputeBiomeDefinitionDigest(reread) == ComputeBiomeDefinitionDigest(definition));
        // The canonical text is a fixed point: writing what was read gives the same bytes.
        const Array<uint8> again = WriteDefinition(reread);
        REQUIRE(GetText(again) == GetText(bytes));
    }

    // Authoring order of sets does not change the canonical bytes.
    BiomeDefinition reordered = library[0];
    const BiomePaletteSlot firstSlot = reordered.Slots[0];
    reordered.Slots[0] = reordered.Slots[3];
    reordered.Slots[3] = firstSlot;
    const BiomeSuitabilityCurve firstCurve = reordered.Suitability[0];
    reordered.Suitability[0] = reordered.Suitability[2];
    reordered.Suitability[2] = firstCurve;
    REQUIRE(GetText(WriteDefinition(reordered)) == GetText(WriteDefinition(library[0])));
}

TEST_CASE("One biome library binds to two projects with their own palettes and catalogs", "[biome][source]")
{
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(ReadDefinitionFixture("dry_upland.biome.json")));
    REQUIRE(library.TryAdd(ReadDefinitionFixture("temperate_lowland.biome.json")));
    const GenerationDigest libraryDigest = ComputeBiomeLibraryDigest({library.GetData(), library.GetSize()});
    Project first = ReadProject("project_a");
    Project second = ReadProject("project_b");
    REQUIRE(first.Inventory.IsEmpty() == false);

    BiomeDiagnostics diagnostics;
    for (const Project* projectOrNull : {&first, &second})
    {
        REQUIRE(ValidateBiomePalette({library.GetData(), library.GetSize()},
                                     projectOrNull->Palette,
                                     {projectOrNull->Inventory.GetData(), projectOrNull->Inventory.GetSize()},
                                     diagnostics) == BiomeStatus::Success);
        INFO((diagnostics.Items.IsEmpty() == false ? diagnostics.Items[0].Message.View() : std::string_view{}));
        REQUIRE(diagnostics.Items.IsEmpty() == true);
    }
    REQUIRE(ComputeBiomeLibraryDigest({library.GetData(), library.GetSize()}) == libraryDigest);
    REQUIRE(FindBinding(first.Palette, "biome.dry_upland", "ground").Assets[0].Resource.View() !=
            FindBinding(second.Palette, "biome.dry_upland", "ground").Assets[0].Resource.View());
    REQUIRE(ComputeBiomePaletteDigest(first.Palette) != ComputeBiomePaletteDigest(second.Palette));

    // The second project authored its bindings in reverse; its canonical text lists them by (biome, slot).
    Array<uint8> bytes;
    REQUIRE(TryWriteBiomePaletteSource(second.Palette, bytes) == BiomeStatus::Success);
    BiomePalette reread{};
    BiomeSourceReport report{};
    REQUIRE(TryReadBiomePaletteSource(GetText(bytes), reread, report) == BiomeStatus::Success);
    REQUIRE(ComputeBiomePaletteDigest(reread) == ComputeBiomePaletteDigest(second.Palette));
    REQUIRE(reread.Bindings[0].Biome.GetView() == "biome.dry_upland");
    REQUIRE(reread.Bindings[0].Slot.GetView() == "boulders");

    // Moving the first project's palette to the second project names each missing asset with a compatible repair.
    REQUIRE(ValidateBiomePalette({library.GetData(), library.GetSize()},
                                 first.Palette,
                                 {second.Inventory.GetData(), second.Inventory.GetSize()},
                                 diagnostics) == BiomeStatus::Success);
    REQUIRE(diagnostics.Items.IsEmpty() == false);
    for (const BiomeDiagnostic& diagnostic : diagnostics.Items)
    {
        REQUIRE(diagnostic.Code == BiomeDiagnosticCode::MissingAsset);
        REQUIRE(diagnostic.Property.GetView().starts_with("bindings[") == true);
        REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::ReplaceAsset);
    }
}

TEST_CASE("Schema-1 biome ranges upgrade to equivalent curves", "[biome][source]")
{
    const String legacy = ReadFixture("legacy_meadow.biome.json");
    BiomeSourceReport report{};
    const BiomeDefinition upgraded = ReadDefinition(legacy.GetView(), report);
    REQUIRE(report.SourceSchemaVersion == 1);
    REQUIRE(report.WasUpgraded == true);
    REQUIRE(upgraded.Id.GetView() == "biome.legacy_meadow");
    REQUIRE(upgraded.Revision == 4);
    REQUIRE(upgraded.TransitionWidthMetres == 30);
    REQUIRE(upgraded.Transitions.GetSize() == 1);
    REQUIRE(upgraded.Transitions[0].WidthMetres == 30);
    REQUIRE(upgraded.Slots.GetSize() == 2);

    // The upgrade validates once its neighbour, and that neighbour's own neighbour, are in the library.
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(upgraded));
    REQUIRE(library.TryAdd(ReadDefinitionFixture("temperate_lowland.biome.json")));
    REQUIRE(library.TryAdd(ReadDefinitionFixture("dry_upland.biome.json")));
    BiomeDiagnostics diagnostics;
    REQUIRE(ValidateBiomeLibrary({library.GetData(), library.GetSize()}, diagnostics) == BiomeStatus::Success);
    INFO((diagnostics.Items.IsEmpty() == false ? diagnostics.Items[0].Message.View() : std::string_view{}));
    REQUIRE(diagnostics.Items.IsEmpty() == true);

    // Each curve evaluates as the range it came from, inside the field's domain.
    struct Probe final
    {
        EnvironmentFieldChannel Channel;
        float64 Value;
        float64 Expected;
    };
    const Probe probes[] = {
        { .Channel = EnvironmentFieldChannel::Elevation, .Value = 99, .Expected = 0 },
        { .Channel = EnvironmentFieldChannel::Elevation, .Value = 100, .Expected = 1 },
        { .Channel = EnvironmentFieldChannel::Elevation, .Value = 900, .Expected = 1 },
        { .Channel = EnvironmentFieldChannel::Elevation, .Value = 901, .Expected = 0 },
        { .Channel = EnvironmentFieldChannel::Slope, .Value = 0, .Expected = 1 },
        { .Channel = EnvironmentFieldChannel::Slope, .Value = 0.45, .Expected = 0.5 },
        { .Channel = EnvironmentFieldChannel::Wetness, .Value = 0.25, .Expected = 0.5 },
        { .Channel = EnvironmentFieldChannel::Wetness, .Value = 1, .Expected = 0.5 },
    };
    constexpr float64 PROBE_TOLERANCE = 1e-9;
    for (const Probe& probe : probes)
    {
        const BiomeSuitabilityCurve* curveOrNull = nullptr;
        for (const BiomeSuitabilityCurve& curve : upgraded.Suitability)
        {
            curveOrNull = curve.Channel == probe.Channel ? &curve : curveOrNull;
        }
        REQUIRE(curveOrNull != nullptr);
        const float64 difference = EvaluateBiomeSuitability(*curveOrNull, probe.Value) - probe.Expected;
        REQUIRE(difference * difference < PROBE_TOLERANCE);
    }

    // Saving writes schema 2; reading that back is identical and no longer an upgrade.
    const Array<uint8> bytes = WriteDefinition(upgraded);
    REQUIRE(GetText(bytes).find("\"schema\": 2") != std::string_view::npos);
    BiomeSourceReport rereport{};
    const BiomeDefinition reread = ReadDefinition(GetText(bytes), rereport);
    REQUIRE(rereport.WasUpgraded == false);
    REQUIRE(ComputeBiomeDefinitionDigest(reread) == ComputeBiomeDefinitionDigest(upgraded));
}

TEST_CASE("Biome read failures name the property and the next step", "[biome][source]")
{
    BiomeDefinition definition{};
    BiomeSourceReport report{};
    REQUIRE(TryReadBiomeDefinitionSource(R"({"schema": 3, "id": "biome.future"})", definition, report) ==
            BiomeStatus::InvalidSource);
    REQUIRE(report.Failure.Code == BiomeDiagnosticCode::UnsupportedSchema);
    REQUIRE(report.Failure.Property.GetView() == "schema");
    REQUIRE(report.SourceSchemaVersion == 3);

    REQUIRE(TryReadBiomeDefinitionSource(R"({"schema": 2, "id": "biome.x", "colour": "red"})", definition, report) ==
            BiomeStatus::InvalidSource);
    REQUIRE(report.Failure.Property.GetView() == "colour");
    REQUIRE(report.Failure.Repair.Description.View().find("colour") != std::string_view::npos);

    REQUIRE(
        TryReadBiomeDefinitionSource(
            R"({"schema": 2, "id": "biome.x", "suitability": [{"field": "terrain.height", "units": "metres", "points": []}]})",
            definition,
            report) == BiomeStatus::InvalidSource);
    REQUIRE(report.Failure.Code == BiomeDiagnosticCode::MissingReference);
    REQUIRE(report.Failure.Property.GetView() == "suitability[0].field");

    REQUIRE(TryReadBiomeDefinitionSource(
                R"({"schema": 2, "id": "biome.x", "slots": [{"id": "ground", "kind": "texture"}]})",
                definition,
                report) == BiomeStatus::InvalidSource);
    REQUIRE(report.Failure.Property.GetView() == "slots[0].kind");
    REQUIRE(report.Failure.Repair.Description.View().find("rock_variant") != std::string_view::npos);

    REQUIRE(TryReadBiomeDefinitionSource("{not json", definition, report) == BiomeStatus::InvalidSource);
    REQUIRE(report.Failure.Code == BiomeDiagnosticCode::MalformedSource);
}
