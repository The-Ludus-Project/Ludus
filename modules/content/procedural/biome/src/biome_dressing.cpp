#include <ludus/content/procedural/biome/biome_dressing.h>

#include <ludus/content/foliage_cook/foliage_cook.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural
{
namespace
{
using foundation::BorrowedView;
using foundation::StaticArray;
namespace math = foundation::math;

constexpr float64 WOODLAND_RISE = 0.35;
constexpr float64 CLIFF_RISE = 0.85;
constexpr float32 TALUS_RISE = 0.25F;
constexpr usize HIGHLAND_BIOMES = 2;

[[nodiscard]] bool MakeDefinition(std::string_view id, bool isRock, BiomeDefinition& outDefinition) noexcept
{
    BiomeSuitabilityCurve slope;
    slope.Channel = EnvironmentFieldChannel::Slope;
    slope.Units = BiomeCurveUnits::RiseOverRun;
    return outDefinition.Id.TryAssign(id) == foundation::StringStatus::Ok &&
           slope.Points.TryAdd({ .Value = WOODLAND_RISE, .Suitability = isRock == true ? 0.0 : 1.0 }) == true &&
           slope.Points.TryAdd({ .Value = CLIFF_RISE, .Suitability = isRock == true ? 1.0 : 0.0 }) == true &&
           outDefinition.Suitability.TryAdd(slope) == true;
}

[[nodiscard]] uint16 QuantizeCoverage(float32 amount) noexcept
{
    return static_cast<uint16>(math::Floor(static_cast<float64>(amount) * foliage_cook::FOLIAGE_FIELD_UNITS_ONE + 0.5));
}
} // namespace

BiomeDressingStatus TryComposeBiomeDressing(const EnvironmentTerrainSource& terrainSource,
                                            const BiomeClassification& classification,
                                            usize rockBiome,
                                            BorrowedView<const uint8> exclusions,
                                            BiomeDressing& outDressing) noexcept
{
    const terrain::TerrainFieldGrid& grid = terrainSource.Grid;
    const usize count = terrain::GetTerrainSampleCount(grid);
    const BorrowedView<const float32> heights = terrainSource.ElevationMetres;
    if (terrain::IsTerrainFieldGridValid(grid) == false || heights.IsValid() == false || heights.GetSize() != count)
    {
        return BiomeDressingStatus::InvalidTerrain;
    }
    if (exclusions.IsValid() == false || exclusions.GetSize() != count)
    {
        return BiomeDressingStatus::MissingMask;
    }
    const terrain::TerrainSampleRegion& region = classification.GetRegion();
    const BorrowedView<const BiomeSampleWeights> samples = classification.GetSamples();
    if (rockBiome >= classification.GetBiomes().GetSize() || samples.GetSize() != count ||
        region.Minimum.X != terrainSource.DomainOriginSample.X ||
        region.Minimum.Z != terrainSource.DomainOriginSample.Z ||
        region.Maximum.X - region.Minimum.X != grid.Columns - 1 ||
        region.Maximum.Z - region.Minimum.Z != grid.Rows - 1 || classification.GetSummary().UncoveredSamples != 0)
    {
        return BiomeDressingStatus::InvalidClassification;
    }
    BiomeDressing candidate;
    if (candidate.Ground.TryResize(count * BIOME_DRESSING_PLANES) == false ||
        candidate.Woodland.TryResize(count) == false || candidate.Scree.TryResize(count) == false ||
        candidate.Rock.TryResize(count) == false)
    {
        return BiomeDressingStatus::AllocationFailed;
    }
    const auto getRock = [&](usize index) {
        return static_cast<float32>(samples[index].GetUnits(rockBiome)) / BIOME_WEIGHT_UNITS;
    };
    for (usize i = 0; i < count; ++i)
    {
        if (math::IsFinite(heights[i]) == false)
        {
            return BiomeDressingStatus::InvalidTerrain;
        }
        // Use the strongest uphill source, so a corner does not accumulate extra debris.
        float32 supply = 0;
        const auto consider = [&](usize neighbour, float32 spacing) {
            const float32 rise = (heights[neighbour] - heights[i]) / spacing;
            supply = math::Max(supply, getRock(neighbour) * math::Clamp(rise / TALUS_RISE, 0.0F, 1.0F));
        };
        if (i % grid.Columns != 0)
        {
            consider(i - 1, grid.SpacingXMetres);
        }
        if (i % grid.Columns + 1 < grid.Columns)
        {
            consider(i + 1, grid.SpacingXMetres);
        }
        if (i >= grid.Columns)
        {
            consider(i - grid.Columns, grid.SpacingZMetres);
        }
        if (i + grid.Columns < count)
        {
            consider(i + grid.Columns, grid.SpacingZMetres);
        }
        const float32 rock = getRock(i);
        const float32 scree = (1 - rock) * supply;
        const float32 woodland = (1 - rock) - scree;
        candidate.Ground[i] = woodland;
        candidate.Ground[count + i] = scree;
        candidate.Ground[2 * count + i] = rock;
        const bool isOpen = exclusions[i] == 0;
        candidate.Woodland[i] = isOpen == true ? QuantizeCoverage(woodland) : 0;
        candidate.Scree[i] = isOpen == true ? QuantizeCoverage(scree) : 0;
        candidate.Rock[i] = isOpen == true ? QuantizeCoverage(rock) : 0;
    }
    outDressing = foundation::Move(candidate);
    return BiomeDressingStatus::Success;
}

BiomeDressingStatus TryBuildHighlandDressing(const EnvironmentTerrainSource& terrainSource,
                                             BorrowedView<const uint8> exclusions,
                                             BiomeDressing& outDressing) noexcept
{
    EnvironmentFieldSet fields;
    EnvironmentTerrainSource source = terrainSource;
    source.ShouldComputeDrainage = false;
    const EnvironmentFieldStatus fieldStatus = TryBuildEnvironmentFieldSet({ .TerrainOrNull = &source }, fields);
    if (fieldStatus == EnvironmentFieldStatus::AllocationFailed)
    {
        return BiomeDressingStatus::AllocationFailed;
    }
    if (fieldStatus != EnvironmentFieldStatus::Success)
    {
        return BiomeDressingStatus::InvalidTerrain;
    }
    StaticArray<BiomeDefinition, HIGHLAND_BIOMES> definitions;
    BiomeClassificationRecipe recipe;
    BiomeClassifier classifier;
    BiomeDiagnostics findings;
    BiomeClassification classification;
    BiomeClassificationFailure failure;
    if (MakeDefinition("highland.rock", true, definitions[0]) == false ||
        MakeDefinition("highland.woodland", false, definitions[1]) == false ||
        recipe.Id.TryAssign("highland") != foundation::StringStatus::Ok)
    {
        return BiomeDressingStatus::InvalidClassification;
    }
    const BiomeStatus creation =
        TryCreateBiomeClassifier({definitions.GetData(), HIGHLAND_BIOMES}, recipe, classifier, findings);
    if (creation != BiomeStatus::Success)
    {
        return creation == BiomeStatus::AllocationFailed ? BiomeDressingStatus::AllocationFailed
                                                         : BiomeDressingStatus::InvalidClassification;
    }
    const BiomeClassificationStatus result =
        classifier.TryClassify(fields, fields.GetDomainRegion(), classification, failure);
    if (result != BiomeClassificationStatus::Success)
    {
        return result == BiomeClassificationStatus::AllocationFailed ? BiomeDressingStatus::AllocationFailed
                                                                     : BiomeDressingStatus::InvalidClassification;
    }
    // EG2 orders the enabled definitions by ID. Resolve the role by name even if those IDs change.
    const usize rock = classification.GetBiomes()[0].GetView() == definitions[0].Id.GetView() ? 0 : 1;
    return TryComposeBiomeDressing(source, classification, rock, exclusions, outDressing);
}
} // namespace ludus::content::procedural
