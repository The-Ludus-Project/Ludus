// Installed-SDK evidence for EG1 biome definitions: the installed Ludus::ProceduralBiome validates a definition and a
// palette, writes the canonical source and reads it back to the same digest. See
// docs/architecture/environment-generation.md#biome-definitions-eg1-implemented.
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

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
           procedural::EvaluateBiomeSuitability(elevation, HIGH_GROUND_METRES) == 1;
}
