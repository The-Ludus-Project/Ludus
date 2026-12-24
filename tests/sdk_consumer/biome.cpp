// Installed-SDK evidence for EG1 biome definitions: the installed Ludus::ProceduralBiome validates a definition and a
// palette, writes the canonical source and reads it back to the same digest, then classifies (EG2) a small terrain. See
// docs/architecture/environment-generation.md#biome-definitions-eg1-implemented.
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace
{
/// Classifies nine samples at one height with a definition that suits it.
[[nodiscard]] bool TryClassifyPlateau(const ludus::content::procedural::BiomeDefinition& definition,
                                      ludus::foundation::float32 elevationMetres) noexcept
{
    namespace procedural = ludus::content::procedural;
    constexpr ludus::foundation::uint32 SIDE_SAMPLES = 3;
    constexpr ludus::foundation::usize SAMPLE_COUNT = 9;
    ludus::foundation::Array<ludus::foundation::float32> elevations;
    if (elevations.TryResize(SAMPLE_COUNT, elevationMetres) == false)
    {
        return false;
    }
    procedural::EnvironmentTerrainSource terrain{};
    terrain.SourceRevision = 1;
    terrain.Grid = { .Columns = SIDE_SAMPLES, .Rows = SIDE_SAMPLES, .SpacingXMetres = 1, .SpacingZMetres = 1 };
    terrain.ElevationMetres = {elevations.GetData(), elevations.GetSize()};
    procedural::EnvironmentFieldSet fields;
    procedural::BiomeClassificationRecipe recipe;
    procedural::BiomeClassifier classifier;
    procedural::BiomeDiagnostics findings;
    procedural::BiomeClassification result;
    procedural::BiomeClassificationFailure failure{};
    return recipe.Id.TryAssign("recipe.sdk_consumer") == ludus::foundation::StringStatus::Ok &&
           procedural::TryBuildEnvironmentFieldSet({ .TerrainOrNull = &terrain }, fields) ==
               procedural::EnvironmentFieldStatus::Success &&
           procedural::TryCreateBiomeClassifier({&definition, 1}, recipe, classifier, findings) ==
               procedural::BiomeStatus::Success &&
           classifier.TryClassify(fields, fields.GetDomainRegion(), result, failure) ==
               procedural::BiomeClassificationStatus::Success &&
           result.GetSamples().GetSize() == SAMPLE_COUNT && result.GetSummary().UncoveredSamples == 0 &&
           result.GetSamples()[0].GetUnits(0) == procedural::BIOME_WEIGHT_UNITS;
}
} // namespace

bool ExerciseInstalledBiome() noexcept
{
    namespace procedural = ludus::content::procedural;
    constexpr ludus::foundation::float64 HIGH_GROUND_METRES = 800;
    procedural::BiomeDefinition definition;
    procedural::BiomeSuitabilityCurve elevation;
    procedural::BiomePaletteSlot ground;
    procedural::BiomePalette palette;
    procedural::BiomePaletteBinding binding;
    procedural::BiomeAssetRecord record;
    elevation.Channel = procedural::EnvironmentFieldChannel::Elevation;
    elevation.Units = procedural::BiomeCurveUnits::Metres;
    ground.Kind = procedural::BiomeAssetKind::Material;
    if (definition.Id.TryAssign("biome.sdk_consumer") != ludus::foundation::StringStatus::Ok ||
        elevation.Points.TryAdd({ .Value = 0, .Suitability = 0 }) == false ||
        elevation.Points.TryAdd({ .Value = HIGH_GROUND_METRES, .Suitability = 1 }) == false ||
        definition.Suitability.TryAdd(elevation) == false ||
        ground.Id.TryAssign("ground") != ludus::foundation::StringStatus::Ok ||
        definition.Slots.TryAdd(ground) == false ||
        palette.Id.TryAssign("palette.sdk_consumer") != ludus::foundation::StringStatus::Ok ||
        binding.Biome.TryAssign("biome.sdk_consumer") != ludus::foundation::StringStatus::Ok ||
        binding.Slot.TryAssign("ground") != ludus::foundation::StringStatus::Ok ||
        record.Resource.Set("material/ground") == false ||
        record.Kind.TryAssign("material") != ludus::foundation::StringStatus::Ok)
    {
        return false;
    }
    procedural::BiomePaletteAsset asset;
    asset.Resource = record.Resource;
    if (binding.Assets.TryAdd(asset) == false || palette.Bindings.TryAdd(binding) == false)
    {
        return false;
    }
    const procedural::BiomeDefinition definitions[] = {definition};
    const procedural::BiomeAssetRecord inventory[] = {record};
    procedural::BiomeDiagnostics library;
    procedural::BiomeDiagnostics findings;
    if (procedural::ValidateBiomeLibrary({definitions, 1}, library) != procedural::BiomeStatus::Success ||
        library.Items.IsEmpty() == false ||
        procedural::ValidateBiomePalette({definitions, 1}, palette, {inventory, 1}, findings) !=
            procedural::BiomeStatus::Success ||
        findings.Items.IsEmpty() == false)
    {
        return false;
    }
    ludus::foundation::Array<ludus::foundation::uint8> bytes;
    procedural::BiomeDefinition readBack;
    procedural::BiomeSourceReport report;
    return procedural::TryWriteBiomeDefinitionSource(definition, bytes) == procedural::BiomeStatus::Success &&
           procedural::TryReadBiomeDefinitionSource(
               std::string_view(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()),
               readBack,
               report) == procedural::BiomeStatus::Success &&
           procedural::ComputeBiomeDefinitionDigest(readBack) == procedural::ComputeBiomeDefinitionDigest(definition) &&
           procedural::EvaluateBiomeSuitability(elevation, HIGH_GROUND_METRES) == 1 &&
           TryClassifyPlateau(definition, static_cast<ludus::foundation::float32>(HIGH_GROUND_METRES)) == true;
}
