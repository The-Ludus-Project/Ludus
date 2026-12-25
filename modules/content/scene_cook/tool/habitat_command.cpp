#include "habitat_command.h"

#include "biome_command_io.h"
#include "environment_inputs.h"
#include "tool_output.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/habitat_plan.h>
#include <ludus/content/procedural/biome/habitat_recipe.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::tools::cook
{
namespace
{
using foundation::Array;
using foundation::core::float64;
using foundation::core::uint64;
using foundation::core::usize;
namespace procedural = content::procedural;

/// Parsed `habitat` command line. Paths are relative to Root.
struct HabitatArguments final
{
    std::string_view Root;
    std::string_view Recipe;
    std::string_view Terrain;
    std::string_view Climate;
    std::string_view BiomeRecipe;
    Array<std::string_view> Definitions;
    std::string_view Species;
    procedural::HabitatPoint PositionMetres{};
    bool HasPosition = false;
};

/// The option a text belongs to, or null for any other argument.
[[nodiscard]] std::string_view* FindTextOption(std::string_view argument, HabitatArguments& inoutArguments) noexcept
{
    if (argument == "--terrain")
    {
        return &inoutArguments.Terrain;
    }
    if (argument == "--climate")
    {
        return &inoutArguments.Climate;
    }
    if (argument == "--biome-recipe")
    {
        return &inoutArguments.BiomeRecipe;
    }
    return argument == "--species" ? &inoutArguments.Species : nullptr;
}

/// Subcommand, ROOT and HABITAT, in order.
constexpr int SUBCOMMAND_OPERAND = 2;
constexpr int ROOT_OPERAND = 3;
constexpr int RECIPE_OPERAND = 4;

[[nodiscard]] bool TryParseArguments(int argc, char** argv, HabitatArguments& outArguments) noexcept
{
    if (argc <= RECIPE_OPERAND)
    {
        return false;
    }
    outArguments.Root = argv[ROOT_OPERAND];
    outArguments.Recipe = argv[RECIPE_OPERAND];
    for (int i = RECIPE_OPERAND + 1; i < argc; ++i)
    {
        const std::string_view argument = argv[i];
        std::string_view* const optionOrNull = FindTextOption(argument, outArguments);
        if (optionOrNull != nullptr && i + 1 < argc)
        {
            *optionOrNull = argv[i + 1];
            ++i;
        }
        else if (argument == "--at" && i + 2 < argc)
        {
            if (TryParseNumber(argv[i + 1], outArguments.PositionMetres.XMetres) == false ||
                TryParseNumber(argv[i + 2], outArguments.PositionMetres.ZMetres) == false)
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
    return outArguments.BiomeRecipe.empty() == outArguments.Definitions.IsEmpty();
}

/// Read and validate a recipe, printing findings to a descriptor.
[[nodiscard]] bool
TryLoadPlanner(const HabitatArguments& arguments, int descriptor, procedural::HabitatPlanner& outPlanner) noexcept
{
    content::Bytes bytes;
    if (TryReadInput(arguments.Root, arguments.Recipe, procedural::MAX_BIOME_SOURCE_BYTES, bytes) == false)
    {
        return false;
    }
    procedural::HabitatRecipe recipe;
    procedural::BiomeSourceReport report;
    if (procedural::TryReadHabitatRecipeSource(bytes.String(), recipe, report) != procedural::BiomeStatus::Success)
    {
        WriteDiagnostic(descriptor, arguments.Recipe, report.Failure);
        return false;
    }
    procedural::BiomeDiagnostics diagnostics;
    const procedural::BiomeStatus status = procedural::TryCreateHabitatPlanner(recipe, outPlanner, diagnostics);
    for (const procedural::BiomeDiagnostic& diagnostic : diagnostics.Items)
    {
        WriteDiagnostic(descriptor, arguments.Recipe, diagnostic);
    }
    if (status != procedural::BiomeStatus::Success && diagnostics.Items.IsEmpty() == true)
    {
        WriteAll(2, "habitat: the recipe exceeds its bounds or memory is unavailable\n");
    }
    return status == procedural::BiomeStatus::Success;
}

/// Every input of one plan, kept alive while it is used.
struct HabitatInputs final
{
    procedural::EnvironmentFieldSet Fields;
    procedural::BiomeClassification Classification;
    procedural::HabitatWater Water;
    procedural::HabitatSources Sources{};
};

[[nodiscard]] bool ReportHabitatFailure(const content::MessageText& message,
                                        const content::MessageText& repair) noexcept
{
    WriteAll(2, "habitat: ");
    WriteAll(2, message.View());
    WriteAll(2, "\n  repair: ");
    WriteAll(2, repair.View());
    WriteAll(2, "\n");
    return false;
}

[[nodiscard]] bool TryLoadInputs(const HabitatArguments& arguments,
                                 const procedural::HabitatPlanner& planner,
                                 HabitatInputs& outInputs) noexcept
{
    const procedural::HabitatRecipe& recipe = planner.GetRecipe();
    procedural::BiomeClassifier classifier;
    if (arguments.BiomeRecipe.empty() == false &&
        TryLoadClassifier(arguments.Root, arguments.BiomeRecipe, arguments.Definitions.AsView(), classifier) == false)
    {
        return false;
    }
    const EnvironmentInputs environment
    {
        .Root = arguments.Root,
        .Terrain = arguments.Terrain,
        .Climate = arguments.Climate,
        .ShouldComputeDrainage =
            recipe.HasDrainageWater == true || IsDrainageUsed(planner) == true || IsDrainageUsed(classifier) == true,
    };
    if (TryBuildFields(environment, outInputs.Fields) == false)
    {
        return false;
    }
    if (arguments.BiomeRecipe.empty() == false)
    {
        procedural::BiomeClassificationFailure failure{};
        if (classifier.TryClassify(outInputs.Fields,
                                   outInputs.Fields.GetDomainRegion(),
                                   outInputs.Classification,
                                   failure) != procedural::BiomeClassificationStatus::Success)
        {
            return ReportHabitatFailure(failure.Message, failure.Repair);
        }
        outInputs.Sources.ClassificationOrNull = &outInputs.Classification;
    }
    if (recipe.HasDrainageWater == true)
    {
        procedural::HabitatFailure failure{};
        if (procedural::TryBuildHabitatDrainageWater(outInputs.Fields,
                                                     recipe.DrainageWater,
                                                     outInputs.Water,
                                                     failure) != procedural::HabitatStatus::Success)
        {
            return ReportHabitatFailure(failure.Message, failure.Repair);
        }
        outInputs.Sources.WaterOrNull = &outInputs.Water;
    }
    return true;
}

void WriteCount(std::string_view before, uint64 count, std::string_view after) noexcept
{
    WriteAll(1, before);
    WriteUnsigned(1, static_cast<usize>(count));
    WriteAll(1, after);
}

void WriteScore(const procedural::HabitatScore& score) noexcept
{
    WritePercent(static_cast<float64>(score.Units), static_cast<float64>(procedural::HABITAT_SCORE_UNITS));
}

void WritePoint(const procedural::HabitatPoint& point) noexcept
{
    WritePosition(point.XMetres, point.ZMetres);
    WriteAll(1, " m");
}

/// Name of a factor, marked when its source is not bound.
void WriteFactorName(const procedural::HabitatFactor& factor) noexcept
{
    WriteAll(1, procedural::GetHabitatFactorName(factor));
    WriteAll(1, factor.IsBound == true ? "" : " (not bound, ignored)");
}

void WriteKey(uint64 key) noexcept
{
    const procedural::HabitatSiteKeyText text = procedural::GetHabitatSiteKeyText(key);
    WriteAll(1, text.GetView());
}

/// Why nodes fall short of a minimum, factor by factor.
void WriteLimits(const procedural::HabitatScoreSummary& summary) noexcept
{
    for (const procedural::HabitatFactorCount& count : summary.Factors)
    {
        if (count.LimitedNodes > 0 || count.Factor.IsBound == false)
        {
            WriteCount("  limits ", count.LimitedNodes, " nodes: ");
            WriteFactorName(count.Factor);
            WriteAll(1, "\n");
        }
    }
}

void WriteSpecies(const procedural::HabitatPlan& plan, const procedural::HabitatSpeciesSummary& species) noexcept
{
    WriteAll(1, "species ");
    WriteAll(1, species.Id.GetView());
    WriteCount(": ", species.Habitat.SuitableNodes, " of ");
    WriteCount("", plan.GetLattice().GetNodeCount(), " nodes suitable, ");
    WriteCount("", species.ReachableNodes, " reachable, ");
    WriteCount("", species.DisconnectedNodes, " disconnected in ");
    WriteCount("", species.DisconnectedGroupCount, " areas, ");
    WriteCount("", species.Habitat.NoSpawnNodes, " in no-spawn regions\n");
    WriteLimits(species.Habitat);
    WriteCount("  population limit ",
               species.PopulationLimit,
               species.IsLimitedByMaximum == true ? ", the authored maximum\n" : "\n");
}

void WriteGroup(const procedural::HabitatPlan& plan, const procedural::HabitatGroup& group) noexcept
{
    WriteCount("  area ", group.Id, " from ");
    WritePoint(plan.GetLattice().GetSamplePosition(group.Anchor));
    WriteCount(": ", group.EligibleNodes, " eligible nodes, ");
    if (group.HasRefuge == true)
    {
        WriteCount("limit ", group.PopulationLimit, " set by ");
        WriteAll(1, procedural::GetHabitatSiteKindName(group.LimitKind));
        WriteAll(1, " in ");
        WriteAll(1, procedural::GetBiomeSeasonName(group.LimitSeason));
        WriteAll(1, "\n");
        return;
    }
    WriteAll(1, "no refuge can be reached");
    if (group.Barrier != procedural::HABITAT_NO_INDEX)
    {
        WriteAll(1, "; barrier ");
        WriteAll(1, plan.GetBarriers()[group.Barrier].GetView());
        WriteAll(1, " cuts it off");
    }
    WriteAll(1, "\n");
}

void WriteSite(const procedural::HabitatPlan& plan, const procedural::HabitatSite& site) noexcept
{
    WriteAll(1, "  site ");
    WriteKey(site.Key);
    WriteAll(1, " at ");
    WritePoint(site.PositionMetres);
    WriteAll(1, ": score ");
    WriteScore(site.Score);
    if (site.Score.Limit != procedural::HABITAT_NO_FACTOR)
    {
        WriteAll(1, " limited by ");
        WriteFactorName(plan.GetRules()[site.Rule].Ground.Factors[site.Score.Limit].Factor);
    }
    WriteCount(", capacity ", site.Capacity, "");
    if (site.IsAuthored == true)
    {
        WriteAll(1, ", authored as ");
        WriteAll(1, site.AuthoredId.GetView());
    }
    WriteAll(1, site.IsSuitable == true ? "" : ", on unsuitable ground");
    WriteAll(1, site.IsConnected == true ? "\n" : ", no refuge can be reached\n");
}

void WriteRule(const procedural::HabitatPlan& plan, usize index) noexcept
{
    const procedural::HabitatRuleSummary& rule = plan.GetRules()[index];
    WriteAll(1, "  sites ");
    WriteAll(1, rule.Id.GetView());
    WriteAll(1, " (");
    WriteAll(1, procedural::GetHabitatSiteKindName(rule.Kind));
    WriteCount("): ", rule.AuthoredSites, " authored, ");
    WriteCount("", rule.ProposedSites, " proposed, ");
    WriteCount("", rule.RemovedSites, " removed, ");
    WriteCount("", rule.TooCloseCandidates, " too close, ");
    WriteCount("", rule.OverLimitCandidates, " over the maximum\n");
    if (rule.AuthoredSites + rule.ProposedSites == 0)
    {
        WriteAll(1, "  absent: the best ground scores ");
        WriteScore(rule.Ground.Best);
        WriteAll(1, " at ");
        WritePoint(plan.GetLattice().GetSamplePosition(rule.Ground.BestSample));
        WriteAll(1, "; the rule needs ");
        WritePercent(static_cast<float64>(rule.Ground.MinimumUnits),
                     static_cast<float64>(procedural::HABITAT_SCORE_UNITS));
        WriteAll(1, "\n");
    }
    WriteLimits(rule.Ground);
    for (const procedural::HabitatSite& site : plan.GetSites())
    {
        if (site.Rule == index)
        {
            WriteSite(plan, site);
        }
    }
}

/// Next step for an unresolved corridor.
[[nodiscard]] std::string_view GetCorridorRepair(procedural::HabitatCorridorReason reason) noexcept
{
    switch (reason)
    {
        case procedural::HabitatCorridorReason::NoSite:
            return "a rule it joins has no site; widen that rule or author a site";
        case procedural::HabitatCorridorReason::Barrier:
            return "leave a gap in the barrier, or accept the separation";
        case procedural::HabitatCorridorReason::Ground:
            return "slopes or water separate the sites; raise the slope limit, let it cross water or author a nearer "
                   "site";
        case procedural::HabitatCorridorReason::TooLong:
            return "raise maximum_length_metres or author a nearer site";
        case procedural::HabitatCorridorReason::None:
            break;
    }
    return "";
}

void WriteCorridor(const procedural::HabitatPlan& plan, const procedural::HabitatCorridor& corridor) noexcept
{
    WriteAll(1, "  corridor ");
    WriteAll(1, corridor.Rule.GetView());
    WriteAll(1, " (");
    WriteAll(1, procedural::GetBiomeSeasonName(corridor.Season));
    WriteAll(1, ")");
    if (corridor.FromSite != procedural::HABITAT_NO_INDEX)
    {
        WriteAll(1, " from ");
        WriteKey(plan.GetSites()[corridor.FromSite].Key);
    }
    WriteAll(1, ": ");
    WriteAll(1, procedural::GetHabitatCorridorStatusName(corridor.Status));
    if (corridor.Route.ToSite != procedural::HABITAT_NO_INDEX)
    {
        WriteAll(1, " to ");
        WriteKey(plan.GetSites()[corridor.Route.ToSite].Key);
        WriteAll(1, ", ");
        WriteNumber(1, corridor.Route.LengthMetres);
        WriteAll(1, " m");
    }
    WriteAll(1, "\n");
    if (corridor.Barrier != procedural::HABITAT_NO_INDEX)
    {
        WriteAll(1, "    barrier ");
        WriteAll(1, plan.GetBarriers()[corridor.Barrier].GetView());
        WriteAll(1, " crosses the ");
        WriteNumber(1, corridor.BlockedRoute.LengthMetres);
        WriteAll(1, " m route at ");
        WritePoint(corridor.CrossingMetres);
        WriteAll(1, "\n");
    }
    if (corridor.Status == procedural::HabitatCorridorStatus::Unresolved)
    {
        WriteAll(1, "    ");
        WriteAll(1, procedural::GetHabitatCorridorReasonName(corridor.Reason));
        WriteAll(1, ": ");
        WriteAll(1, GetCorridorRepair(corridor.Reason));
        WriteAll(1, "\n");
    }
}

void WritePlan(const procedural::HabitatPlanner& planner,
               const HabitatInputs& inputs,
               const procedural::HabitatPlan& plan) noexcept
{
    const procedural::HabitatLattice& lattice = plan.GetLattice();
    WriteAll(1, "recipe ");
    WriteDigest(planner.GetDigest());
    WriteAll(1, "\nplan   ");
    WriteDigest(plan.GetDigest());
    WriteCount("\nnodes  ", lattice.Columns, " by ");
    WriteCount("", lattice.Rows, ", every ");
    WriteCount("", lattice.Stride, " samples\n");
    if (inputs.Sources.WaterOrNull != nullptr)
    {
        WriteCount("water  ", inputs.Water.GetWetSampleCount(), " wet samples\n");
    }
    for (usize species = 0; species < plan.GetSpecies().GetSize(); ++species)
    {
        WriteSpecies(plan, plan.GetSpecies()[species]);
        for (const procedural::HabitatGroup& group : plan.GetGroups())
        {
            if (group.Species == species)
            {
                WriteGroup(plan, group);
            }
        }
        for (usize rule = 0; rule < plan.GetRules().GetSize(); ++rule)
        {
            if (plan.GetRules()[rule].Species == species)
            {
                WriteRule(plan, rule);
            }
        }
        for (const procedural::HabitatCorridor& corridor : plan.GetCorridors())
        {
            if (corridor.Species == species)
            {
                WriteCorridor(plan, corridor);
            }
        }
    }
    for (const uint64 key : plan.GetUnmatchedRemovals())
    {
        WriteAll(1, "removed site ");
        WriteKey(key);
        WriteAll(1, " matches no proposal; delete it from removed_sites if it is no longer needed\n");
    }
}

int RunCheck(const HabitatArguments& arguments) noexcept
{
    procedural::HabitatPlanner planner;
    if (TryLoadPlanner(arguments, 1, planner) == false)
    {
        return EXIT_FAILED;
    }
    WriteAll(1, "habitat check: no findings\n");
    return EXIT_OK;
}

int RunPlan(const HabitatArguments& arguments) noexcept
{
    procedural::HabitatPlanner planner;
    HabitatInputs inputs;
    if (TryLoadPlanner(arguments, 2, planner) == false || TryLoadInputs(arguments, planner, inputs) == false)
    {
        return EXIT_FAILED;
    }
    procedural::HabitatSurvey survey;
    procedural::HabitatPlan plan;
    procedural::HabitatFailure failure{};
    if (planner.TrySurvey(inputs.Fields, inputs.Sources, inputs.Fields.GetDomainRegion(), survey, failure) !=
            procedural::HabitatStatus::Success ||
        planner.TryPlan({&survey, 1}, plan, failure) != procedural::HabitatStatus::Success)
    {
        static_cast<void>(ReportHabitatFailure(failure.Message, failure.Repair));
        return EXIT_FAILED;
    }
    WritePlan(planner, inputs, plan);
    return EXIT_OK;
}

void WriteInspectedScore(std::string_view kind, const procedural::HabitatInspectedScore& score) noexcept
{
    WriteAll(1, kind);
    WriteAll(1, score.Id.GetView());
    WriteAll(1, ": score ");
    WriteScore(score.Score);
    WriteAll(1, score.Score.Units >= score.MinimumUnits ? ", suitable (needs " : ", unsuitable (needs ");
    WritePercent(static_cast<float64>(score.MinimumUnits), static_cast<float64>(procedural::HABITAT_SCORE_UNITS));
    WriteAll(1, ")\n");
}

void WriteInspectedFactor(const procedural::EnvironmentFieldSet& fields,
                          const procedural::HabitatInspectedScore& score,
                          usize index) noexcept
{
    const procedural::HabitatInspectedFactor& factor = score.Factors[index];
    WriteAll(1, "  ");
    WriteFactorName(factor.Factor);
    if (factor.Factor.IsBound == true)
    {
        if (factor.Factor.Source != procedural::HabitatFactorSource::Biome)
        {
            WriteAll(1, " ");
            WriteNumber(1, factor.Value);
            const bool isField = factor.Factor.Source == procedural::HabitatFactorSource::Field;
            const bool isWater = factor.Factor.Source == procedural::HabitatFactorSource::WaterDistance;
            WriteAll(1, " ");
            WriteAll(1,
                     isField == true   ? GetUnitsText(fields.GetDescriptor(factor.Factor.Channel).Units)
                     : isWater == true ? std::string_view("m")
                                       : std::string_view("of 1"));
        }
        WriteAll(1, ": suitability ");
        WriteNumber(1, factor.Suitability);
        WriteAll(1, factor.IsNeutralFallback == true ? " (neutral value, no source)" : "");
    }
    WriteAll(1, score.Score.Limit == index ? ", the limit\n" : "\n");
}

int RunInspect(const HabitatArguments& arguments) noexcept
{
    procedural::HabitatPlanner planner;
    HabitatInputs inputs;
    if (TryLoadPlanner(arguments, 2, planner) == false || TryLoadInputs(arguments, planner, inputs) == false)
    {
        return EXIT_FAILED;
    }
    const Array<procedural::HabitatSpecies>& species = planner.GetRecipe().Species;
    usize index = 0;
    while (index < species.GetSize() && species[index].Id.GetView() != arguments.Species)
    {
        ++index;
    }
    if (index == species.GetSize())
    {
        static_cast<void>(
            ReportFailure(arguments.Recipe, ": no species has the --species ID; use an ID of the recipe\n"));
        return EXIT_FAILED;
    }
    procedural::HabitatInspection inspection;
    procedural::HabitatFailure failure{};
    if (planner.TryInspect(inputs.Fields, inputs.Sources, index, arguments.PositionMetres, inspection, failure) !=
        procedural::HabitatStatus::Success)
    {
        static_cast<void>(ReportHabitatFailure(failure.Message, failure.Repair));
        return EXIT_FAILED;
    }
    WriteAll(1, "node at ");
    WritePoint(inspection.PositionMetres);
    WriteAll(1, "\n");
    if (inspection.NoSpawn.IsEmpty() == false)
    {
        WriteAll(1, "inside the no-spawn region ");
        WriteAll(1, inspection.NoSpawn.GetView());
        WriteAll(1, "\n");
    }
    WriteInspectedScore("species ", inspection.Habitat);
    for (usize factor = 0; factor < inspection.Habitat.Factors.GetSize(); ++factor)
    {
        WriteInspectedFactor(inputs.Fields, inspection.Habitat, factor);
    }
    for (const procedural::HabitatInspectedScore& site : inspection.Sites)
    {
        WriteInspectedScore("sites ", site);
        for (usize factor = 0; factor < site.Factors.GetSize(); ++factor)
        {
            // The species' own factors are printed above; repeat one only where it limits the rule.
            if (site.Factors[factor].Factor.IsSiteFactor == true || site.Score.Limit == factor)
            {
                WriteInspectedFactor(inputs.Fields, site, factor);
            }
        }
    }
    return EXIT_OK;
}
} // namespace

int RunHabitat(int argc, char** argv) noexcept
{
    HabitatArguments arguments;
    if (TryParseArguments(argc, argv, arguments) == false)
    {
        return EXIT_USAGE;
    }
    const std::string_view subcommand = argv[SUBCOMMAND_OPERAND];
    const bool isInspection = arguments.HasPosition == true && arguments.Species.empty() == false;
    const bool isPlan = arguments.HasPosition == false && arguments.Species.empty() == true;
    if (subcommand == "check" && isPlan == true && arguments.Terrain.empty() == true &&
        arguments.Climate.empty() == true && arguments.BiomeRecipe.empty() == true)
    {
        return RunCheck(arguments);
    }
    if (subcommand == "plan" && isPlan == true && arguments.Terrain.empty() == false)
    {
        return RunPlan(arguments);
    }
    if (subcommand == "inspect" && isInspection == true && arguments.Terrain.empty() == false)
    {
        return RunInspect(arguments);
    }
    return EXIT_USAGE;
}
} // namespace ludus::tools::cook
