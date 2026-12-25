#include "biome_classify_command.h"

#include "biome_command_io.h"
#include "environment_inputs.h"
#include "tool_output.h"

#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::tools::cook
{
namespace
{
using foundation::Array;
using foundation::core::float64;
using foundation::core::usize;
namespace procedural = content::procedural;
namespace terrain = content::terrain;
using procedural::EnvironmentFieldChannel;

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

    /// The compared inputs, for the fields a classifier reads.
    [[nodiscard]] EnvironmentInputs GetInputs(const procedural::BiomeClassifier& classifier) const noexcept
    {
        return
        {
            .Root = Root,
            .Terrain = Terrain,
            .Climate = Climate,
            .ShouldComputeDrainage = IsDrainageUsed(classifier),
        };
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

int ReportClassificationFailure(const procedural::BiomeClassificationFailure& failure) noexcept
{
    WriteAll(2, "biome: ");
    WriteAll(2, failure.Message.View());
    WriteAll(2, "\n  repair: ");
    WriteAll(2, failure.Repair.View());
    WriteAll(2, "\n");
    return EXIT_FAILED;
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
    if (TryBuildFields(arguments.GetInputs(classifier), fields) == false)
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
    EnvironmentInputs baselineInputs = arguments.GetInputs(classifier);
    baselineInputs.Terrain = arguments.BaselineTerrain.empty() == true ? arguments.Terrain : arguments.BaselineTerrain;
    baselineInputs.Climate = arguments.BaselineClimate.empty() == true ? arguments.Climate : arguments.BaselineClimate;
    if (TryBuildFields(baselineInputs, baselineFields) == false)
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
    if (TryBuildFields(arguments.GetInputs(classifier), fields) == false)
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
    if (TryLoadClassifier(arguments.Root, arguments.Recipe, arguments.Definitions.AsView(), classifier) == false)
    {
        return EXIT_FAILED;
    }
    return isInspection == true ? RunInspect(arguments, classifier) : RunClassify(arguments, classifier);
}
} // namespace ludus::tools::cook
