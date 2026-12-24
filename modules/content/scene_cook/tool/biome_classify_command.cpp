#include "biome_classify_command.h"

#include "biome_command_io.h"
#include "tool_output.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain_format/terrain_format.h>
#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <string_view>

namespace ludus::tools::cook
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::core::float32;
using foundation::core::float64;
using foundation::core::int32;
using foundation::core::int64;
using foundation::core::uint8;
using foundation::core::usize;
namespace procedural = content::procedural;
namespace terrain = content::terrain;
using procedural::EnvironmentFieldChannel;
using terrain::TerrainCookStatus;

/// Files of a cooked terrain revision inside its directory.
constexpr std::string_view TERRAIN_MANIFEST_FILE = "/manifest.lutrn";
constexpr std::string_view TERRAIN_PAGES_FILE = "/pages.bin";
/// Largest page pack: a full domain of signed 32-bit pages, with room for headers and halos.
constexpr usize MAX_PAGE_PACK_BYTES = usize{1} << 28U;

/// Parsed `biome classify` or `biome inspect` command line. Paths are relative to Root.
struct ClassifyArguments final
{
    std::string_view Root;
    std::string_view Recipe;
    Array<std::string_view> Definitions;
    std::string_view Terrain;
    std::string_view Climate;
    std::string_view BaselineTerrain;
    std::string_view BaselineClimate;
    float64 XMetres = 0;
    float64 ZMetres = 0;
    bool HasPosition = false;

    [[nodiscard]] bool HasBaseline() const noexcept
    {
        return BaselineTerrain.empty() == false || BaselineClimate.empty() == false;
    }
};

/// The option a path belongs to, or null for any other argument.
[[nodiscard]] std::string_view* FindPathOption(std::string_view argument, ClassifyArguments& inoutArguments) noexcept
{
    if (argument == "--terrain")
    {
        return &inoutArguments.Terrain;
    }
    if (argument == "--climate")
    {
        return &inoutArguments.Climate;
    }
    if (argument == "--baseline-terrain")
    {
        return &inoutArguments.BaselineTerrain;
    }
    return argument == "--baseline-climate" ? &inoutArguments.BaselineClimate : nullptr;
}

[[nodiscard]] bool TryParseArguments(int argc, char** argv, bool isInspection, ClassifyArguments& outArguments) noexcept
{
    constexpr int ROOT_OPERAND = 3;
    constexpr int RECIPE_OPERAND = 4;
    if (argc <= RECIPE_OPERAND)
    {
        return false;
    }
    outArguments.Root = argv[ROOT_OPERAND];
    outArguments.Recipe = argv[RECIPE_OPERAND];
    for (int i = RECIPE_OPERAND + 1; i < argc; ++i)
    {
        const std::string_view argument = argv[i];
        std::string_view* const optionOrNull = FindPathOption(argument, outArguments);
        if (optionOrNull != nullptr && i + 1 < argc)
        {
            *optionOrNull = argv[i + 1];
            ++i;
        }
        else if (argument == "--at" && i + 2 < argc)
        {
            if (TryParseNumber(argv[i + 1], outArguments.XMetres) == false ||
                TryParseNumber(argv[i + 2], outArguments.ZMetres) == false)
            {
                return false;
            }
            outArguments.HasPosition = true;
            i += 2;
        }
        else if (argument.starts_with("--") == true || outArguments.Definitions.TryAdd(argument) == false)
        {
            return false;
        }
    }
    return outArguments.Definitions.IsEmpty() == false && outArguments.Terrain.empty() == false &&
           outArguments.HasPosition == isInspection && (isInspection == false || outArguments.HasBaseline() == false);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the path names the message, as in a diagnostic.
[[nodiscard]] bool ReportFailure(std::string_view path, std::string_view message) noexcept
{
    WriteAll(2, path);
    WriteAll(2, message);
    return false;
}

/// A decoded terrain revision: its source grid and complete elevation field.
struct TerrainField final
{
    terrain::TerrainFieldGrid Grid{};
    terrain::TerrainSampleAddress Origin{};
    foundation::uint64 Revision = 0;
    Array<float32> ElevationMetres;
};

/// Copy one page's core samples into the domain field.
[[nodiscard]] bool TryCopyPage(const terrain::TerrainPage& page,
                               const terrain::TerrainRevisionLayout& layout,
                               usize pageIndex,
                               TerrainField& inoutField) noexcept
{
    const usize cells = layout.CellsPerPage;
    const usize firstColumn = (pageIndex % layout.PagesX) * cells;
    const usize firstRow = (pageIndex / layout.PagesX) * cells;
    for (usize row = 0; row <= cells; ++row)
    {
        for (usize column = 0; column <= cells; ++column)
        {
            float64 height = 0;
            if (terrain::TryGetTerrainPageHeight(page, static_cast<int32>(column), static_cast<int32>(row), height) !=
                TerrainCookStatus::Success)
            {
                return false;
            }
            inoutField.ElevationMetres[(firstRow + row) * inoutField.Grid.Columns + firstColumn + column] =
                static_cast<float32>(height);
        }
    }
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): ROOT precedes a path below it, as in TryReadInput.
[[nodiscard]] bool TryLoadTerrain(std::string_view root, std::string_view directory, TerrainField& outField) noexcept
{
    foundation::String manifestPath;
    foundation::String pagesPath;
    if (manifestPath.TryAppend(directory) != foundation::StringStatus::Ok ||
        manifestPath.TryAppend(TERRAIN_MANIFEST_FILE) != foundation::StringStatus::Ok ||
        pagesPath.TryAppend(directory) != foundation::StringStatus::Ok ||
        pagesPath.TryAppend(TERRAIN_PAGES_FILE) != foundation::StringStatus::Ok)
    {
        return ReportFailure(directory, ": out of memory\n");
    }
    content::Bytes manifestBytes;
    content::Bytes pageBytes;
    if (TryReadInput(root, manifestPath.GetView(), content::terrain_format::MAX_MANIFEST_BYTES, manifestBytes) ==
            false ||
        TryReadInput(root, pagesPath.GetView(), MAX_PAGE_PACK_BYTES, pageBytes) == false)
    {
        return false;
    }
    terrain::TerrainManifest manifest;
    if (terrain::TryReadTerrainManifest({manifestBytes.Data().data(), manifestBytes.Data().size()}, manifest) !=
        TerrainCookStatus::Success)
    {
        return ReportFailure(manifestPath.GetView(), ": not a valid terrain manifest; cook the terrain again\n");
    }
    const terrain::TerrainRevisionLayout& layout = manifest.GetLayout();
    outField.Grid =
    {
        .Columns = layout.PagesX * layout.CellsPerPage + 1,
        .Rows = layout.PagesZ * layout.CellsPerPage + 1,
        .SpacingXMetres = layout.SpacingMetres,
        .SpacingZMetres = layout.SpacingMetres,
    };
    outField.Revision = layout.Revision;
    // A valid manifest keeps its sample addresses inside the signed lattice.
    outField.Origin =
    {
        .X = layout.FirstPage.X * static_cast<int64>(layout.CellsPerPage),
        .Z = layout.FirstPage.Z * static_cast<int64>(layout.CellsPerPage),
    };
    if (outField.ElevationMetres.TryResize(terrain::GetTerrainSampleCount(outField.Grid)) == false)
    {
        return ReportFailure(directory, ": out of memory\n");
    }
    const BorrowedView<const uint8> pack{pageBytes.Data().data(), pageBytes.Data().size()};
    const BorrowedView<const terrain::TerrainPageRecord> records = manifest.GetPageRecords();
    for (usize i = 0; i < records.GetSize(); ++i)
    {
        const terrain::TerrainPageRecord& record = records[i];
        terrain::TerrainPage page;
        if (record.ByteOffset > pack.GetSize() || record.ByteSize > pack.GetSize() - record.ByteOffset ||
            terrain::TryReadTerrainPage(manifest,
                                        i,
                                        {pack.GetDataOrNull() + record.ByteOffset, record.ByteSize},
                                        page) != TerrainCookStatus::Success ||
            TryCopyPage(page, layout, i, outField) == false)
        {
            return ReportFailure(pagesPath.GetView(), ": a page does not match the manifest; cook the terrain again\n");
        }
    }
    return true;
}

/// Build the fields of one terrain and optional climate. Drainage covers the whole domain, so it is computed only for
/// biomes that read it.
[[nodiscard]] bool TryBuildFields(
    const ClassifyArguments& arguments,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): terrain precedes climate, as in the field sources.
    std::string_view terrainPath,
    std::string_view climatePath,
    const procedural::BiomeClassifier& classifier,
    procedural::EnvironmentFieldSet& outFields) noexcept
{
    TerrainField field;
    if (TryLoadTerrain(arguments.Root, terrainPath, field) == false)
    {
        return false;
    }
    procedural::EnvironmentTerrainSource source{};
    source.SourceRevision = field.Revision;
    source.Grid = field.Grid;
    source.DomainOriginSample = field.Origin;
    source.ElevationMetres = {field.ElevationMetres.GetData(), field.ElevationMetres.GetSize()};
    source.ShouldComputeDrainage = classifier.IsChannelUsed(EnvironmentFieldChannel::DrainageFlowDirection) == true ||
                                   classifier.IsChannelUsed(EnvironmentFieldChannel::DrainageAccumulation) == true ||
                                   classifier.IsChannelUsed(EnvironmentFieldChannel::Wetness) == true;
    procedural::EnvironmentClimateNormals climate;
    if (climatePath.empty() == false)
    {
        content::Bytes bytes;
        if (TryReadInput(arguments.Root, climatePath, content::weather_format::MAX_CLIMATE_BYTES, bytes) == false)
        {
            return false;
        }
        if (procedural::TryBuildEnvironmentClimateNormalsFromBlob({bytes.Data().data(), bytes.Data().size()},
                                                                  0,
                                                                  {},
                                                                  climate) !=
            procedural::EnvironmentFieldStatus::Success)
        {
            return ReportFailure(climatePath, ": not a valid cooked climate; cook the climate again\n");
        }
    }
    const procedural::EnvironmentFieldStatus status = procedural::TryBuildEnvironmentFieldSet(
        { .TerrainOrNull = &source, .ClimateNormalsOrNull = climatePath.empty() == true ? nullptr : &climate },
        outFields);
    if (status != procedural::EnvironmentFieldStatus::Success)
    {
        return ReportFailure(terrainPath,
                             status == procedural::EnvironmentFieldStatus::AllocationFailed
                                 ? ": out of memory while deriving fields\n"
                                 : ": the terrain cannot supply environment fields\n");
    }
    return true;
}

[[nodiscard]] bool TryLoadClassifier(const ClassifyArguments& arguments,
                                     procedural::BiomeClassifier& outClassifier) noexcept
{
    Array<procedural::BiomeDefinition> definitions;
    content::Bytes bytes;
    if (TryLoadDefinitions(arguments.Root,
                           {arguments.Definitions.GetData(), arguments.Definitions.GetSize()},
                           definitions) == false ||
        TryReadInput(arguments.Root, arguments.Recipe, procedural::MAX_BIOME_SOURCE_BYTES, bytes) == false)
    {
        return false;
    }
    procedural::BiomeClassificationRecipe recipe;
    procedural::BiomeSourceReport report;
    if (procedural::TryReadBiomeRecipeSource(bytes.String(), recipe, report) != procedural::BiomeStatus::Success)
    {
        WriteDiagnostic(2, arguments.Recipe, report.Failure);
        return false;
    }
    procedural::BiomeDiagnostics diagnostics;
    const procedural::BiomeStatus status =
        procedural::TryCreateBiomeClassifier({definitions.GetData(), definitions.GetSize()},
                                             recipe,
                                             outClassifier,
                                             diagnostics);
    for (const procedural::BiomeDiagnostic& diagnostic : diagnostics.Items)
    {
        // Library findings name their definition; recipe findings belong to the recipe file.
        const bool isRecipe = diagnostic.Target == procedural::BiomePropertyKind::Recipe;
        const bool hasFile = isRecipe == false && diagnostic.Element < arguments.Definitions.GetSize();
        WriteDiagnostic(2,
                        isRecipe == true  ? arguments.Recipe
                        : hasFile == true ? arguments.Definitions[diagnostic.Element]
                                          : std::string_view("library"),
                        diagnostic);
    }
    if (status != procedural::BiomeStatus::Success && diagnostics.Items.IsEmpty() == true)
    {
        WriteAll(2, "biome: the library or recipe exceeds its bounds or memory is unavailable\n");
    }
    return status == procedural::BiomeStatus::Success;
}

int ReportClassificationFailure(const procedural::BiomeClassificationFailure& failure) noexcept
{
    WriteAll(2, "biome: ");
    WriteAll(2, failure.Message.View());
    WriteAll(2, "\n  repair: ");
    WriteAll(2, failure.Repair.View());
    WriteAll(2, "\n");
    return EXIT_FAILED;
}

/// Percent with two decimals of a share of a total.
void WritePercent(float64 share, float64 total) noexcept
{
    constexpr float64 HUNDREDTHS_PER_WHOLE = 10000.0;
    constexpr float64 HUNDREDTHS_PER_PERCENT = 100.0;
    WriteNumber(1, foundation::math::Floor(share / total * HUNDREDTHS_PER_WHOLE + 0.5) / HUNDREDTHS_PER_PERCENT);
    WriteAll(1, "%");
}

void WritePosition(float64 xMetres, float64 zMetres) noexcept
{
    WriteAll(1, "(");
    WriteNumber(1, xMetres);
    WriteAll(1, ", ");
    WriteNumber(1, zMetres);
    WriteAll(1, ")");
}

/// World metres of a sample of the field set's domain.
void WriteSamplePosition(const procedural::EnvironmentFieldSet& fields, terrain::TerrainSampleAddress sample) noexcept
{
    float64 xMetres = 0;
    float64 zMetres = 0;
    if (fields.TryGetSampleWorldPosition(sample, xMetres, zMetres) == procedural::EnvironmentFieldStatus::Success)
    {
        WritePosition(xMetres, zMetres);
    }
}

void WriteRegion(const procedural::EnvironmentFieldSet& fields, const terrain::TerrainSampleRegion& region) noexcept
{
    WriteSamplePosition(fields, region.Minimum);
    WriteAll(1, " to ");
    WriteSamplePosition(fields, region.Maximum);
    WriteAll(1, " m");
}

void WriteDigestLine(std::string_view name, const procedural::GenerationDigest& digest) noexcept
{
    WriteAll(1, name);
    WriteAll(1, " ");
    WriteDigest(digest);
    WriteAll(1, "\n");
}

void WriteCountLine(std::string_view name, usize count) noexcept
{
    if (count > 0)
    {
        WriteAll(1, name);
        WriteUnsigned(1, count);
        WriteAll(1, "\n");
    }
}

void WriteClassification(const procedural::EnvironmentFieldSet& fields,
                         const procedural::BiomeClassification& result) noexcept
{
    const usize sampleCount = result.GetSamples().GetSize();
    const procedural::BiomeClassificationSummary& summary = result.GetSummary();
    WriteDigestLine("rules  ", result.GetClassifierDigest());
    WriteDigestLine("inputs ", result.GetInputKey());
    WriteDigestLine("weights", result.GetDigest());
    WriteAll(1, "region ");
    WriteRegion(fields, result.GetRegion());
    WriteAll(1, ", ");
    WriteUnsigned(1, sampleCount);
    WriteAll(1, " samples\n");
    for (usize i = 0; i < result.GetBiomes().GetSize(); ++i)
    {
        const procedural::BiomeCoverage& coverage = result.GetCoverage()[i];
        WriteAll(1, "biome ");
        WriteAll(1, result.GetBiomes()[i].GetView());
        WriteAll(1, ": ");
        WriteUnsigned(1, coverage.RegionSamples);
        WriteAll(1, " samples, ");
        WritePercent(static_cast<float64>(coverage.WeightUnits),
                     static_cast<float64>(sampleCount) * static_cast<float64>(procedural::BIOME_WEIGHT_UNITS));
        WriteAll(1, " of the weight\n");
    }
    WriteCountLine("fallback samples: ", summary.FallbackSamples);
    WriteCountLine("tied samples: ", summary.TieSamples);
    WriteCountLine("locked samples: ", summary.LockedSamples);
    WriteCountLine("constrained samples: ", summary.ConstrainedSamples);
    WriteCountLine("truncated samples: ", summary.TruncatedSamples);
    WriteAll(1, "uncovered samples: ");
    WriteUnsigned(1, summary.UncoveredSamples);
    WriteAll(1, "\n");
    if (summary.UncoveredSamples > 0)
    {
        WriteAll(1, "  first at ");
        WriteSamplePosition(fields, summary.FirstUncovered);
        WriteAll(1, " m; inspect it, then widen a suitability curve or set the recipe's fallback\n");
    }
}

void WriteUpdate(const procedural::EnvironmentFieldSet& fields, const procedural::BiomeUpdateReport& report) noexcept
{
    WriteAll(1, "changed inputs:");
    for (usize i = 0; i < report.ChangedInputs.GetSize(); ++i)
    {
        if (report.ChangedInputs[i] == true)
        {
            WriteAll(1, " ");
            WriteAll(1, procedural::GetEnvironmentFieldChannelName(static_cast<EnvironmentFieldChannel>(i)));
        }
    }
    if (report.HasInputChange == false)
    {
        WriteAll(1, " none\n");
        return;
    }
    WriteAll(1, "\n  over ");
    WriteRegion(fields, report.InputRegion);
    WriteAll(1, "\nreevaluated samples: ");
    WriteUnsigned(1, report.EvaluatedSamples);
    WriteAll(1, "\nchanged samples: ");
    WriteUnsigned(1, report.Change.ChangedSamples);
    WriteAll(1, "\n");
    if (report.Change.ChangedSamples > 0)
    {
        WriteAll(1, "  over ");
        WriteRegion(fields, report.Change.ChangedRegion);
        WriteAll(1, "\n");
    }
}

int RunClassify(const ClassifyArguments& arguments, const procedural::BiomeClassifier& classifier) noexcept
{
    procedural::EnvironmentFieldSet fields;
    if (TryBuildFields(arguments, arguments.Terrain, arguments.Climate, classifier, fields) == false)
    {
        return EXIT_FAILED;
    }
    procedural::BiomeClassification result;
    procedural::BiomeClassificationFailure failure{};
    if (arguments.HasBaseline() == false)
    {
        if (classifier.TryClassify(fields, fields.GetDomainRegion(), result, failure) !=
            procedural::BiomeClassificationStatus::Success)
        {
            return ReportClassificationFailure(failure);
        }
        WriteClassification(fields, result);
        return EXIT_OK;
    }
    procedural::EnvironmentFieldSet baselineFields;
    if (TryBuildFields(arguments,
                       arguments.BaselineTerrain.empty() == true ? arguments.Terrain : arguments.BaselineTerrain,
                       arguments.BaselineClimate.empty() == true ? arguments.Climate : arguments.BaselineClimate,
                       classifier,
                       baselineFields) == false)
    {
        return EXIT_FAILED;
    }
    procedural::BiomeClassification baseline;
    procedural::BiomeUpdateReport report{};
    if (classifier.TryClassify(baselineFields, baselineFields.GetDomainRegion(), baseline, failure) !=
            procedural::BiomeClassificationStatus::Success ||
        classifier.TryUpdate(baseline, baselineFields, fields, result, report, failure) !=
            procedural::BiomeClassificationStatus::Success)
    {
        return ReportClassificationFailure(failure);
    }
    WriteClassification(fields, result);
    WriteUpdate(fields, report);
    return EXIT_OK;
}

/// Unit suffix of an inspected value.
[[nodiscard]] std::string_view GetUnitsText(procedural::EnvironmentFieldUnits units) noexcept
{
    using procedural::EnvironmentFieldUnits;
    switch (units)
    {
        case EnvironmentFieldUnits::Metres:
            return "m";
        case EnvironmentFieldUnits::RiseOverRun:
            return "rise/run";
        case EnvironmentFieldUnits::RadiansClockwiseFromNorth:
            return "rad clockwise from North";
        case EnvironmentFieldUnits::InverseMetres:
            return "1/m";
        case EnvironmentFieldUnits::DegreesCelsius:
            return "degrees C";
        case EnvironmentFieldUnits::MillimetresPerHour:
            return "mm/h";
        case EnvironmentFieldUnits::MetresPerSecond:
            return "m/s";
        case EnvironmentFieldUnits::SampleCount:
            return "samples";
        default:
            return "of 1";
    }
}

void WriteCandidate(const procedural::BiomeInspectedCandidate& candidate) noexcept
{
    constexpr float64 UNITS = static_cast<float64>(procedural::BIOME_WEIGHT_UNITS);
    WriteAll(1, "biome ");
    WriteAll(1, candidate.Biome.GetView());
    WriteAll(1, ": score ");
    WriteNumber(1, candidate.Score);
    WriteAll(1, " = weight ");
    WriteNumber(1, candidate.Weight);
    for (const procedural::BiomeInspectedFactor& factor : candidate.Factors)
    {
        WriteAll(1, " x ");
        WriteAll(1, procedural::GetEnvironmentFieldChannelName(factor.Channel));
        WriteAll(1, " ");
        WriteNumber(1, factor.Suitability);
    }
    if (candidate.ExcludedBy.IsEmpty() == false)
    {
        WriteAll(1, ", excluded by ");
        WriteAll(1, candidate.ExcludedBy.GetView());
    }
    WriteAll(1, "; share ");
    WritePercent(static_cast<float64>(candidate.ProposedUnits), UNITS);
    WriteAll(1, ", blended ");
    WritePercent(static_cast<float64>(candidate.FinalUnits), UNITS);
    WriteAll(1, "\n");
}

int RunInspect(const ClassifyArguments& arguments, const procedural::BiomeClassifier& classifier) noexcept
{
    procedural::EnvironmentFieldSet fields;
    if (TryBuildFields(arguments, arguments.Terrain, arguments.Climate, classifier, fields) == false)
    {
        return EXIT_FAILED;
    }
    procedural::BiomeInspection inspection;
    procedural::BiomeClassificationFailure failure{};
    if (classifier.TryInspect(fields, arguments.XMetres, arguments.ZMetres, inspection, failure) !=
        procedural::BiomeClassificationStatus::Success)
    {
        return ReportClassificationFailure(failure);
    }
    WriteAll(1, "sample at ");
    WritePosition(inspection.WorldXMetres, inspection.WorldZMetres);
    WriteAll(1, " m\n");
    for (const procedural::BiomeInspectedInput& input : inspection.Inputs)
    {
        WriteAll(1, "input ");
        WriteAll(1, procedural::GetEnvironmentFieldChannelName(input.Channel));
        WriteAll(1, ": ");
        if (input.IsFlatAspect == true)
        {
            WriteAll(1, "flat ground, no direction\n");
            continue;
        }
        WriteNumber(1, input.Value);
        WriteAll(1, " ");
        WriteAll(1, GetUnitsText(fields.GetDescriptor(input.Channel).Units));
        WriteAll(1, input.IsNeutralFallback == true ? " (neutral value, no source)\n" : "\n");
    }
    for (const procedural::BiomeInspectedCandidate& candidate : inspection.Candidates)
    {
        WriteCandidate(candidate);
    }
    const procedural::BiomeSampleWeights& result = inspection.Result;
    WriteAll(1, "region ");
    if (result.IsUncovered() == true)
    {
        WriteAll(1, "none: no enabled biome covers the sample\n");
        return EXIT_OK;
    }
    WriteAll(1, inspection.Candidates[result.Region].Biome.GetView());
    if (result.IsLocked == true)
    {
        WriteAll(1, ", locked by ");
        WriteAll(1, inspection.LockedBy.GetView());
    }
    WriteAll(1,
             result.IsFallback == true ? ", the recipe's fallback\n"
             : result.IsTie == true    ? ", first by ID among equal shares\n"
                                       : "\n");
    return EXIT_OK;
}
} // namespace

int RunBiomeClassification(int argc, char** argv, bool isInspection) noexcept
{
    ClassifyArguments arguments;
    if (TryParseArguments(argc, argv, isInspection, arguments) == false)
    {
        return EXIT_USAGE;
    }
    procedural::BiomeClassifier classifier;
    if (TryLoadClassifier(arguments, classifier) == false)
    {
        return EXIT_FAILED;
    }
    return isInspection == true ? RunInspect(arguments, classifier) : RunClassify(arguments, classifier);
}
} // namespace ludus::tools::cook
