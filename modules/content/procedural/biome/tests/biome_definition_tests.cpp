// EG1 biome definitions: units, evaluation, base resolution, validation with repairs, order-independent digests and
// palette checks against a project asset catalog.
#include <ludus/content/procedural/biome/biome_definition.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <limits>
#include <string_view>

namespace
{
using namespace ludus::content::procedural;
using Catch::Matchers::WithinAbs;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::float64;
using ludus::foundation::usize;

constexpr float64 TOLERANCE = 1e-12;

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

BiomePaletteSlot MakeSlot(std::string_view id, BiomeAssetKind kind, float64 density = 0)
{
    return { .Id = MakeId(id), .Kind = kind, .DensityLimitPerSquareMetre = density };
}

/// A dry, rocky definition.
BiomeDefinition MakeDry()
{
    BiomeDefinition definition{};
    definition.Id = MakeId("biome.dry");
    definition.Revision = 2;
    definition.TransitionWidthMetres = 40;
    REQUIRE(definition.Suitability.TryAdd(
        MakeCurve(EnvironmentFieldChannel::Elevation, BiomeCurveUnits::Metres, {{500, 0}, {800, 1}, {2000, 1}})));
    REQUIRE(definition.Suitability.TryAdd(
        MakeCurve(EnvironmentFieldChannel::Slope, BiomeCurveUnits::SlopeDegrees, {{0, 1}, {40, 1}, {50, 0}})));
    REQUIRE(definition.Transitions.TryAdd({ .Neighbour = MakeId("biome.wet"), .WidthMetres = 90 }));
    REQUIRE(definition.Slots.TryAdd(MakeSlot("ground", BiomeAssetKind::Material)));
    REQUIRE(definition.Slots.TryAdd(MakeSlot("boulders", BiomeAssetKind::RockVariant, 0.02)));
    REQUIRE(definition.Slots.TryAdd(MakeSlot("winter_ground", BiomeAssetKind::SeasonalAppearance)));
    REQUIRE(definition.Seasons.TryAdd({ .Season = BiomeSeason::Winter, .Slot = MakeId("winter_ground") }));
    return definition;
}

/// A wet, wooded definition.
BiomeDefinition MakeWet()
{
    BiomeDefinition definition{};
    definition.Id = MakeId("biome.wet");
    definition.Weight = 2;
    REQUIRE(definition.Suitability.TryAdd(
        MakeCurve(EnvironmentFieldChannel::Wetness, BiomeCurveUnits::Percent, {{20, 0}, {50, 1}})));
    REQUIRE(definition.Transitions.TryAdd({ .Neighbour = MakeId("biome.dry"), .WidthMetres = 90 }));
    REQUIRE(definition.Slots.TryAdd(MakeSlot("ground", BiomeAssetKind::Material)));
    REQUIRE(definition.Slots.TryAdd(MakeSlot("canopy", BiomeAssetKind::Species, 0.05)));
    return definition;
}

BiomeDiagnostics Validate(const Array<BiomeDefinition>& definitions)
{
    BiomeDiagnostics diagnostics;
    REQUIRE(ValidateBiomeLibrary({definitions.GetData(), definitions.GetSize()}, diagnostics) == BiomeStatus::Success);
    return diagnostics;
}

BiomeDiagnostic RequireSingle(const BiomeDiagnostics& diagnostics, BiomeDiagnosticCode code)
{
    INFO((diagnostics.Items.IsEmpty() == false ? diagnostics.Items[0].Message.View() : std::string_view{"none"}));
    REQUIRE(diagnostics.Items.GetSize() == 1);
    REQUIRE(diagnostics.Items[0].Code == code);
    return diagnostics.Items[0];
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the resource precedes its kind, as in the catalog.
BiomeAssetRecord MakeRecord(std::string_view resource, std::string_view kind)
{
    BiomeAssetRecord record{};
    REQUIRE(record.Resource.Set(resource) == true);
    REQUIRE(record.Kind.TryAssign(kind) == ludus::foundation::StringStatus::Ok);
    return record;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): biome, slot and resource, outer to inner.
BiomePaletteBinding MakeBinding(std::string_view biome, std::string_view slot, std::string_view resource)
{
    BiomePaletteBinding binding{};
    binding.Biome = MakeId(biome);
    binding.Slot = MakeId(slot);
    BiomePaletteAsset asset{};
    REQUIRE(asset.Resource.Set(resource) == true);
    REQUIRE(binding.Assets.TryAdd(asset) == true);
    return binding;
}
} // namespace

TEST_CASE("Biome spellings round-trip and units match their EG0 field", "[biome]")
{
    for (usize index = 0; index < BIOME_CURVE_UNITS_COUNT; ++index)
    {
        const BiomeCurveUnits units = static_cast<BiomeCurveUnits>(index);
        BiomeCurveUnits parsed = BiomeCurveUnits::Metres;
        REQUIRE(TryParseBiomeCurveUnits(GetBiomeCurveUnitsName(units), parsed) == true);
        REQUIRE(parsed == units);
    }
    for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
    {
        const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
        EnvironmentFieldChannel parsed = EnvironmentFieldChannel::Elevation;
        REQUIRE(TryParseEnvironmentFieldChannelName(GetEnvironmentFieldChannelName(channel), parsed) == true);
        REQUIRE(parsed == channel);
    }
    BiomeAssetKind kind = BiomeAssetKind::Material;
    REQUIRE(TryParseBiomeAssetKind("rock_variant", kind) == true);
    REQUIRE(kind == BiomeAssetKind::RockVariant);
    BiomeSeason season = BiomeSeason::Spring;
    REQUIRE(TryParseBiomeSeason("autumn", season) == true);
    REQUIRE(season == BiomeSeason::Autumn);
    REQUIRE(TryParseBiomeSeason("monsoon", season) == false);

    REQUIRE(IsBiomeCurveUnitsCompatible(EnvironmentFieldChannel::Slope, BiomeCurveUnits::RiseOverRun) == true);
    REQUIRE(IsBiomeCurveUnitsCompatible(EnvironmentFieldChannel::Slope, BiomeCurveUnits::SlopeDegrees) == true);
    REQUIRE(IsBiomeCurveUnitsCompatible(EnvironmentFieldChannel::Slope, BiomeCurveUnits::Metres) == false);
    REQUIRE(IsBiomeCurveUnitsCompatible(EnvironmentFieldChannel::Wetness, BiomeCurveUnits::Percent) == true);
    REQUIRE(IsBiomeCurveUnitsCompatible(EnvironmentFieldChannel::DrainageFlowDirection, BiomeCurveUnits::Metres) ==
            false);
    REQUIRE(IsBiomeCatalogKindAccepted(BiomeAssetKind::RockVariant, "mesh") == true);
    REQUIRE(IsBiomeCatalogKindAccepted(BiomeAssetKind::RockVariant, "material") == false);
    REQUIRE(IsBiomeCatalogKindAccepted(BiomeAssetKind::Species, "species") == true);
    REQUIRE(IsBiomeIdentifier("biome.dry-upland_2") == true);
    REQUIRE(IsBiomeIdentifier("Biome") == false);
    REQUIRE(IsBiomeIdentifier("2biome") == false);
}

TEST_CASE("Biome suitability interpolates in authored units with inclusive steps", "[biome]")
{
    const BiomeSuitabilityCurve elevation = MakeCurve(EnvironmentFieldChannel::Elevation,
                                                      BiomeCurveUnits::Metres,
                                                      {{100, 0}, {100, 1}, {300, 1}, {500, 0}});
    REQUIRE(EvaluateBiomeSuitability(elevation, 50) == 0);
    REQUIRE(EvaluateBiomeSuitability(elevation, 100) == 1);
    REQUIRE(EvaluateBiomeSuitability(elevation, 300) == 1);
    REQUIRE_THAT(EvaluateBiomeSuitability(elevation, 400), WithinAbs(0.5, TOLERANCE));
    REQUIRE(EvaluateBiomeSuitability(elevation, 900) == 0);

    // One rise over run is a 45 degree slope.
    const BiomeSuitabilityCurve slope =
        MakeCurve(EnvironmentFieldChannel::Slope, BiomeCurveUnits::SlopeDegrees, {{30, 1}, {60, 0}});
    REQUIRE_THAT(EvaluateBiomeSuitability(slope, 1.0), WithinAbs(0.5, TOLERANCE));
    const BiomeSuitabilityCurve wetness =
        MakeCurve(EnvironmentFieldChannel::Wetness, BiomeCurveUnits::Percent, {{0, 0}, {100, 1}});
    REQUIRE_THAT(EvaluateBiomeSuitability(wetness, 0.25), WithinAbs(0.25, TOLERANCE));
    REQUIRE(EvaluateBiomeSuitability(wetness, std::numeric_limits<float64>::quiet_NaN()) == 0);
}

TEST_CASE("Two contrasting biome definitions validate and stay independent of authoring order", "[biome]")
{
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(MakeDry()));
    REQUIRE(library.TryAdd(MakeWet()));
    REQUIRE(Validate(library).Items.IsEmpty() == true);
    const GenerationDigest libraryDigest = ComputeBiomeLibraryDigest({library.GetData(), library.GetSize()});
    const GenerationDigest dryDigest = ComputeBiomeDefinitionDigest(library[0]);

    // Reverse the library and every set.
    Array<BiomeDefinition> reordered;
    REQUIRE(reordered.TryAdd(library[1]));
    REQUIRE(reordered.TryAdd(library[0]));
    BiomeDefinition& dry = reordered[1];
    BiomeSuitabilityCurve firstCurve = dry.Suitability[0];
    dry.Suitability[0] = dry.Suitability[1];
    dry.Suitability[1] = firstCurve;
    BiomePaletteSlot firstSlot = dry.Slots[0];
    dry.Slots[0] = dry.Slots[2];
    dry.Slots[2] = firstSlot;
    REQUIRE(ComputeBiomeDefinitionDigest(dry) == dryDigest);
    REQUIRE(ComputeBiomeLibraryDigest({reordered.GetData(), reordered.GetSize()}) == libraryDigest);

    // A revision is part of identity.
    dry.Revision = 3;
    REQUIRE(ComputeBiomeDefinitionDigest(dry) != dryDigest);

    // Findings for the same faults come out in the same order whatever the authoring order.
    library[0].Slots[1].DensityLimitPerSquareMetre = -1;
    library[1].Weight = -2;
    reordered[1] = library[0];
    reordered[0] = library[1];
    const BiomeDiagnostics forward = Validate(library);
    const BiomeDiagnostics backward = Validate(reordered);
    REQUIRE(forward.Items.GetSize() == 2);
    REQUIRE(backward.Items.GetSize() == 2);
    for (usize i = 0; i < forward.Items.GetSize(); ++i)
    {
        REQUIRE(forward.Items[i].Property.GetView() == backward.Items[i].Property.GetView());
        REQUIRE(forward.Items[i].Message.View() == backward.Items[i].Message.View());
    }
}

TEST_CASE("Biome bases merge by key and reject cycles with a repair", "[biome]")
{
    BiomeDefinition base = MakeWet();
    BiomeDefinition derived{};
    derived.Id = MakeId("biome.wet_high");
    derived.Base = base.Id;
    REQUIRE(derived.Suitability.TryAdd(
        MakeCurve(EnvironmentFieldChannel::Wetness, BiomeCurveUnits::UnitFraction, {{0.6, 0}, {0.9, 1}})));
    REQUIRE(derived.Suitability.TryAdd(
        MakeCurve(EnvironmentFieldChannel::Elevation, BiomeCurveUnits::Metres, {{900, 0}, {1200, 1}})));
    REQUIRE(derived.Slots.TryAdd(MakeSlot("canopy", BiomeAssetKind::Species, 0.01)));
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(derived));
    REQUIRE(library.TryAdd(base));
    BiomeDefinition dry = MakeDry();
    REQUIRE(library.TryAdd(dry));
    REQUIRE(Validate(library).Items.IsEmpty() == true);

    BiomeDefinition resolved{};
    REQUIRE(TryResolveBiomeDefinition({library.GetData(), library.GetSize()}, 0, resolved) == BiomeStatus::Success);
    REQUIRE(resolved.Id.GetView() == "biome.wet_high");
    REQUIRE(resolved.Base.IsEmpty() == true);
    REQUIRE(resolved.Suitability.GetSize() == 2);
    REQUIRE(resolved.Suitability[0].Channel == EnvironmentFieldChannel::Elevation);
    REQUIRE(resolved.Suitability[1].Units == BiomeCurveUnits::UnitFraction); // The derived curve replaced the base's.
    REQUIRE(resolved.Slots.GetSize() == 2);
    REQUIRE(resolved.Slots[0].Id.GetView() == "canopy");
    REQUIRE(resolved.Slots[0].DensityLimitPerSquareMetre == 0.01);
    REQUIRE(resolved.Transitions.GetSize() == 1); // Inherited.

    // wet -> wet_high -> wet is a cycle; each member names the chain and offers to clear its base.
    library[1].Base = MakeId("biome.wet_high");
    REQUIRE(TryResolveBiomeDefinition({library.GetData(), library.GetSize()}, 0, resolved) ==
            BiomeStatus::InvalidSource);
    BiomeDiagnostics diagnostics = Validate(library);
    REQUIRE(diagnostics.Items.GetSize() == 2);
    for (const BiomeDiagnostic& diagnostic : diagnostics.Items)
    {
        REQUIRE(diagnostic.Code == BiomeDiagnosticCode::DependencyCycle);
        REQUIRE(diagnostic.Property.GetView() == "base");
        REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::ClearBase);
        REQUIRE(diagnostic.Repair.IsConfirmationRequired == true);
    }
    REQUIRE(diagnostics.Items[0].Message.View().find("biome.wet -> biome.wet_high -> biome.wet") !=
            std::string_view::npos);
    REQUIRE(TryApplyBiomeDefinitionRepair(diagnostics.Items[0], library) == BiomeStatus::Success);
    REQUIRE(Validate(library).Items.IsEmpty() == true);

    // A missing base offers the nearest library ID.
    library[0].Base = MakeId("biome.wett");
    const BiomeDiagnostic& missing = RequireSingle(Validate(library), BiomeDiagnosticCode::MissingReference);
    REQUIRE(missing.Repair.Kind == BiomeRepairKind::SetReference);
    REQUIRE(missing.Repair.Replacement.View() == "biome.wet");
}

TEST_CASE("Invalid biome curves name the point and offer a compatible repair", "[biome]")
{
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(MakeDry()));
    REQUIRE(library.TryAdd(MakeWet()));

    SECTION("Unordered points sort without confirmation")
    {
        BiomeSuitabilityCurve& curve = library[0].Suitability[0];
        const BiomeCurvePoint first = curve.Points[0];
        curve.Points[0] = curve.Points[2];
        curve.Points[2] = first;
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::InvalidCurve);
        REQUIRE(diagnostic.Property.GetView() == "suitability[terrain.elevation].points");
        REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::SortCurvePoints);
        REQUIRE(diagnostic.Repair.IsConfirmationRequired == false);
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("Suitability above one clamps")
    {
        library[0].Suitability[1].Points[1].Suitability = 1.5;
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::InvalidCurve);
        REQUIRE(diagnostic.Property.GetView() == "suitability[terrain.slope].points[1].suitability");
        REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::ClampValue);
        REQUIRE(diagnostic.Repair.Replacement.View() == "1.0");
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("A value outside the unit's domain clamps to it")
    {
        library[0].Suitability[1].Points[2].Value = 95;
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::InvalidValue);
        REQUIRE(diagnostic.Property.GetView() == "suitability[terrain.slope].points[2].value");
        REQUIRE(diagnostic.Repair.Replacement.View() == "90.0");
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("A single point offers removal")
    {
        library[1].Suitability[0].Points.RemoveLast();
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::InvalidCurve);
        REQUIRE(diagnostic.Biome.GetView() == "biome.wet");
        REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::RemoveEntry);
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(library[1].Suitability.IsEmpty() == true);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("Three equal values are not a step")
    {
        library[0].Suitability[0] = MakeCurve(EnvironmentFieldChannel::Elevation,
                                              BiomeCurveUnits::Metres,
                                              {{100, 0}, {100, 1}, {100, 0.5}, {200, 1}});
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::InvalidCurve);
        REQUIRE(diagnostic.Property.GetView() == "suitability[terrain.elevation].points[2]");
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("A curve that is never suitable names the next step")
    {
        library[1].Suitability[0] =
            MakeCurve(EnvironmentFieldChannel::Wetness, BiomeCurveUnits::Percent, {{20, 0}, {50, 0}});
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::InvalidCurve);
        REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::None);
        REQUIRE(diagnostic.Repair.Description.View().empty() == false);
    }
}

TEST_CASE("Incompatible biome units name the field and the compatible units", "[biome]")
{
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(MakeDry()));
    REQUIRE(library.TryAdd(MakeWet()));
    library[0].Suitability[1].Units = BiomeCurveUnits::Metres;
    const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::IncompatibleUnits);
    REQUIRE(diagnostic.Property.GetView() == "suitability[terrain.slope].units");
    REQUIRE(diagnostic.Message.View().find("terrain.elevation") != std::string_view::npos);
    REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::ConvertUnits);
    REQUIRE(diagnostic.Repair.Replacement.View() == "rise_over_run");
    REQUIRE(diagnostic.Repair.IsConfirmationRequired == true);
    REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
    // The values stay in degrees and now exceed nothing in rise over run, so the definition validates; the author
    // was told to check them.
    REQUIRE(Validate(library).Items.IsEmpty() == true);

    library[1].Suitability[0] =
        MakeCurve(EnvironmentFieldChannel::DrainageFlowDirection, BiomeCurveUnits::Metres, {{0, 0}, {1, 1}});
    const BiomeDiagnostic& categorical = RequireSingle(Validate(library), BiomeDiagnosticCode::IncompatibleUnits);
    REQUIRE(categorical.Repair.Kind == BiomeRepairKind::RemoveEntry);
}

TEST_CASE("Duplicate biome identifiers keep the canonical first entry", "[biome]")
{
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(MakeDry()));
    REQUIRE(library.TryAdd(MakeWet()));

    SECTION("Definitions")
    {
        BiomeDefinition copy = MakeDry();
        copy.Revision = 7;
        REQUIRE(library.TryAdd(copy));
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::DuplicateIdentifier);
        REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::RenameIdentifier);
        REQUIRE(diagnostic.Repair.Replacement.View() == "biome.dry_2");
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("Slots")
    {
        REQUIRE(library[1].Slots.TryAdd(MakeSlot("ground", BiomeAssetKind::Material)));
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::DuplicateIdentifier);
        REQUIRE(diagnostic.Property.GetView() == "slots[ground]");
        REQUIRE(diagnostic.Repair.Replacement.View() == "ground_2");
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("Curves, transitions and seasons")
    {
        REQUIRE(library[0].Suitability.TryAdd(
            MakeCurve(EnvironmentFieldChannel::Elevation, BiomeCurveUnits::Metres, {{0, 1}, {10, 1}})));
        REQUIRE(library[0].Transitions.TryAdd({ .Neighbour = MakeId("biome.wet"), .WidthMetres = 10 }));
        REQUIRE(library[0].Seasons.TryAdd({ .Season = BiomeSeason::Winter, .Slot = MakeId("winter_ground") }));
        BiomeDiagnostics diagnostics = Validate(library);
        REQUIRE(diagnostics.Items.GetSize() == 3);
        while (diagnostics.Items.IsEmpty() == false)
        {
            REQUIRE(diagnostics.Items[0].Code == BiomeDiagnosticCode::DuplicateIdentifier);
            REQUIRE(diagnostics.Items[0].Repair.Kind == BiomeRepairKind::RemoveEntry);
            REQUIRE(TryApplyBiomeDefinitionRepair(diagnostics.Items[0], library) == BiomeStatus::Success);
            diagnostics = Validate(library);
        }
    }
    SECTION("A transition to a misspelt neighbour offers the nearest ID")
    {
        library[0].Transitions[0].Neighbour = MakeId("biome.wte");
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::MissingReference);
        REQUIRE(diagnostic.Property.GetView() == "transitions[biome.wte]");
        REQUIRE(diagnostic.Repair.Replacement.View() == "biome.wet");
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("A seasonal variant must name a seasonal appearance slot")
    {
        library[0].Seasons[0].Slot = MakeId("ground");
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::IncompatibleAsset);
        REQUIRE(diagnostic.Property.GetView() == "seasons[winter].slot");
        REQUIRE(diagnostic.Repair.Replacement.View() == "winter_ground");
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("A material slot places nothing")
    {
        library[1].Slots[0].DensityLimitPerSquareMetre = 0.5;
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::InvalidValue);
        REQUIRE(diagnostic.Property.GetView() == "slots[ground].density_limit_per_square_metre");
        REQUIRE(diagnostic.Repair.Replacement.View() == "0.0");
        REQUIRE(TryApplyBiomeDefinitionRepair(diagnostic, library) == BiomeStatus::Success);
        REQUIRE(Validate(library).Items.IsEmpty() == true);
    }
    SECTION("An invalid ID offers a sanitized one")
    {
        library[1].Id = MakeId("Biome Wet");
        library[0].Transitions.Clear();
        const BiomeDiagnostic& diagnostic = RequireSingle(Validate(library), BiomeDiagnosticCode::InvalidIdentifier);
        REQUIRE(diagnostic.Repair.Replacement.View() == "biome_wet");
    }
}

TEST_CASE("One biome library binds to two projects with different palettes", "[biome]")
{
    Array<BiomeDefinition> library;
    REQUIRE(library.TryAdd(MakeDry()));
    REQUIRE(library.TryAdd(MakeWet()));
    const BorrowedView<const BiomeDefinition> definitions{library.GetData(), library.GetSize()};
    const GenerationDigest libraryDigest = ComputeBiomeLibraryDigest(definitions);

    const BiomeAssetRecord firstCatalog[] = {
        MakeRecord("material/a-sand", "material"),
        MakeRecord("material/a-moss", "material"),
        MakeRecord("material/a-snow", "material"),
        MakeRecord("mesh/a-boulder", "mesh"),
        MakeRecord("mesh/a-oak", "mesh"),
    };
    const BiomeAssetRecord secondCatalog[] = {
        MakeRecord("material/b-dust", "material"),
        MakeRecord("material/b-loam", "material"),
        MakeRecord("material/b-frost", "material"),
        MakeRecord("mesh/b-scree", "mesh"),
        MakeRecord("mesh/b-pine", "mesh"),
        MakeRecord("texture/b-unused", "texture"),
    };
    BiomePalette first{};
    first.Id = MakeId("palette.first");
    REQUIRE(first.Bindings.TryAdd(MakeBinding("biome.dry", "ground", "material/a-sand")));
    REQUIRE(first.Bindings.TryAdd(MakeBinding("biome.dry", "boulders", "mesh/a-boulder")));
    REQUIRE(first.Bindings.TryAdd(MakeBinding("biome.dry", "winter_ground", "material/a-snow")));
    REQUIRE(first.Bindings.TryAdd(MakeBinding("biome.wet", "ground", "material/a-moss")));
    REQUIRE(first.Bindings.TryAdd(MakeBinding("biome.wet", "canopy", "mesh/a-oak")));
    BiomePalette second{};
    second.Id = MakeId("palette.second");
    REQUIRE(second.Bindings.TryAdd(MakeBinding("biome.wet", "canopy", "mesh/b-pine")));
    REQUIRE(second.Bindings.TryAdd(MakeBinding("biome.wet", "ground", "material/b-loam")));
    REQUIRE(second.Bindings.TryAdd(MakeBinding("biome.dry", "winter_ground", "material/b-frost")));
    REQUIRE(second.Bindings.TryAdd(MakeBinding("biome.dry", "boulders", "mesh/b-scree")));
    REQUIRE(second.Bindings.TryAdd(MakeBinding("biome.dry", "ground", "material/b-dust")));

    BiomeDiagnostics diagnostics;
    REQUIRE(ValidateBiomePalette(definitions, first, firstCatalog, diagnostics) == BiomeStatus::Success);
    REQUIRE(diagnostics.Items.IsEmpty() == true);
    REQUIRE(ValidateBiomePalette(definitions, second, secondCatalog, diagnostics) == BiomeStatus::Success);
    REQUIRE(diagnostics.Items.IsEmpty() == true);
    REQUIRE(ComputeBiomeLibraryDigest(definitions) == libraryDigest);
    REQUIRE(ComputeBiomePaletteDigest(first) != ComputeBiomePaletteDigest(second));

    // Binding order is not identity.
    BiomePalette reversed{};
    reversed.Id = second.Id;
    for (usize i = second.Bindings.GetSize(); i > 0; --i)
    {
        REQUIRE(reversed.Bindings.TryAdd(second.Bindings[i - 1]));
    }
    REQUIRE(ComputeBiomePaletteDigest(reversed) == ComputeBiomePaletteDigest(second));

    SECTION("A palette checked against the other project's catalog offers that project's compatible assets")
    {
        REQUIRE(ValidateBiomePalette(definitions, first, secondCatalog, diagnostics) == BiomeStatus::Success);
        REQUIRE(diagnostics.Items.GetSize() == first.Bindings.GetSize());
        for (const BiomeDiagnostic& diagnostic : diagnostics.Items)
        {
            REQUIRE(diagnostic.Code == BiomeDiagnosticCode::MissingAsset);
            REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::ReplaceAsset);
            const bool isProjectB = diagnostic.Repair.Replacement.View().starts_with("material/b-") == true ||
                                    diagnostic.Repair.Replacement.View().starts_with("mesh/b-") == true;
            REQUIRE(isProjectB == true);
        }
        while (diagnostics.Items.IsEmpty() == false)
        {
            REQUIRE(TryApplyBiomePaletteRepair(diagnostics.Items[0], first) == BiomeStatus::Success);
            REQUIRE(ValidateBiomePalette(definitions, first, secondCatalog, diagnostics) == BiomeStatus::Success);
        }
    }
    SECTION("A mesh in a material slot is incompatible")
    {
        REQUIRE(first.Bindings[0].Assets[0].Resource.Set("mesh/a-oak") == true);
        REQUIRE(ValidateBiomePalette(definitions, first, firstCatalog, diagnostics) == BiomeStatus::Success);
        const BiomeDiagnostic& diagnostic = RequireSingle(diagnostics, BiomeDiagnosticCode::IncompatibleAsset);
        REQUIRE(diagnostic.Property.GetView() == "bindings[biome.dry/ground].assets[mesh/a-oak]");
        REQUIRE(diagnostic.Repair.Replacement.View() == "material/a-moss");
        REQUIRE(TryApplyBiomePaletteRepair(diagnostic, first) == BiomeStatus::Success);
        REQUIRE(ValidateBiomePalette(definitions, first, firstCatalog, diagnostics) == BiomeStatus::Success);
        REQUIRE(diagnostics.Items.IsEmpty() == true);
    }
    SECTION("An unbound slot of a covered biome offers a binding")
    {
        first.Bindings.RemoveAt(1);
        REQUIRE(ValidateBiomePalette(definitions, first, firstCatalog, diagnostics) == BiomeStatus::Success);
        const BiomeDiagnostic& diagnostic = RequireSingle(diagnostics, BiomeDiagnosticCode::MissingBinding);
        REQUIRE(diagnostic.Slot.GetView() == "boulders");
        REQUIRE(diagnostic.Repair.Kind == BiomeRepairKind::BindSlot);
        REQUIRE(diagnostic.Repair.Replacement.View() == "mesh/a-boulder");
        REQUIRE(TryApplyBiomePaletteRepair(diagnostic, first) == BiomeStatus::Success);
        REQUIRE(ValidateBiomePalette(definitions, first, firstCatalog, diagnostics) == BiomeStatus::Success);
        REQUIRE(diagnostics.Items.IsEmpty() == true);
    }
    SECTION("A binding of an undeclared slot offers the nearest unbound slot")
    {
        first.Bindings.RemoveAt(1);
        REQUIRE(first.Bindings.TryAdd(MakeBinding("biome.dry", "boulder", "mesh/a-boulder")));
        REQUIRE(ValidateBiomePalette(definitions, first, firstCatalog, diagnostics) == BiomeStatus::Success);
        REQUIRE(diagnostics.Items.GetSize() == 2); // The unknown slot and the unbound one.
        const BiomeDiagnostic* referenceOrNull = nullptr;
        for (const BiomeDiagnostic& diagnostic : diagnostics.Items)
        {
            if (diagnostic.Code == BiomeDiagnosticCode::MissingReference)
            {
                referenceOrNull = &diagnostic;
            }
        }
        REQUIRE(referenceOrNull != nullptr);
        REQUIRE(referenceOrNull->Repair.Replacement.View() == "boulders");
        REQUIRE(TryApplyBiomePaletteRepair(*referenceOrNull, first) == BiomeStatus::Success);
        REQUIRE(ValidateBiomePalette(definitions, first, firstCatalog, diagnostics) == BiomeStatus::Success);
        REQUIRE(diagnostics.Items.IsEmpty() == true);
    }
    SECTION("An empty catalog names the asset to import")
    {
        REQUIRE(ValidateBiomePalette(definitions, first, {}, diagnostics) == BiomeStatus::Success);
        REQUIRE(diagnostics.Items.IsEmpty() == false);
        REQUIRE(diagnostics.Items[0].Repair.Kind == BiomeRepairKind::None);
        REQUIRE(diagnostics.Items[0].Repair.Description.View().find("Import") != std::string_view::npos);
    }
}
