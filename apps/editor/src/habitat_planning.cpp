#include "internal/habitat_planning.h"

#include "internal/biome_files.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QByteArray>

#include <string_view>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace procedural = content::procedural;
using foundation::Array;
using foundation::uint8;
using foundation::usize;

/// A grazing species for a hilly terrain. Its ranges are starting values to replace, not field data.
constexpr std::string_view STARTER = R"json({
  "schema": 1,
  "id": "habitat.new",
  "revision": 1,
  "seed": 1,
  "sample_stride": 1,
  "species": [
    {
      "id": "grazer",
      "name": "Grazer",
      "minimum_suitability": 0.5,
      "suitability": [
        {"field": "terrain.slope", "units": "slope_degrees", "points": [[0, 1], [20, 1], [40, 0]]}
      ],
      "maximum_population": 60,
      "movement": {"maximum_slope_degrees": 45, "can_cross_water": false, "reluctance": 3},
      "sites": [
        {
          "id": "pasture",
          "kind": "feeding",
          "seasons": ["spring", "summer"],
          "minimum_suitability": 0.8,
          "density_per_hectare": 50,
          "spacing_metres": 40,
          "radius_metres": 20,
          "maximum_sites": 4
        },
        {
          "id": "shelter",
          "kind": "refuge",
          "minimum_suitability": 0.5,
          "density_per_hectare": 50,
          "spacing_metres": 40,
          "radius_metres": 20,
          "maximum_sites": 2
        }
      ],
      "corridors": [
        {"id": "autumn_return", "season": "autumn", "from": "pasture", "to": "shelter", "maximum_length_metres": 500}
      ]
    }
  ]
})json";

[[nodiscard]] QString DescribeFinding(const procedural::BiomeDiagnostic& finding)
{
    const QString property = ToQString(finding.Property.GetView());
    const QString message =
        QStringLiteral("%1 %2").arg(ToQString(finding.Message.View()), ToQString(finding.Repair.Description.View()));
    return (property.isEmpty() == true ? message : QStringLiteral("%1: %2").arg(property, message)).trimmed();
}

[[nodiscard]] QString DescribeFindings(const procedural::BiomeDiagnostics& diagnostics)
{
    if (diagnostics.Items.IsEmpty() == true)
    {
        return QStringLiteral(
            "The sources exceed their bounds or memory is unavailable. Remove entries and try again.");
    }
    QString text = DescribeFinding(diagnostics.Items[0]);
    const usize others = diagnostics.Items.GetSize() - 1 + diagnostics.OmittedCount;
    if (others > 0)
    {
        text += QStringLiteral(" (%1 more findings follow.)").arg(others);
    }
    return text;
}

[[nodiscard]] bool TryClassify(const HabitatBiomeInputs& inputs, HabitatPlanningResult& inoutResult, QString& outError)
{
    Array<procedural::BiomeDefinition> definitions;
    procedural::BiomeSourceReport report;
    for (const QString& text : inputs.Definitions)
    {
        const QByteArray bytes = text.toUtf8();
        procedural::BiomeDefinition definition;
        if (procedural::TryReadBiomeDefinitionSource(ToView(bytes), definition, report) !=
            procedural::BiomeStatus::Success)
        {
            outError = QStringLiteral("A biome definition cannot be read. %1 Check it in Tools → Biome Definitions….")
                           .arg(DescribeFinding(report.Failure));
            return false;
        }
        if (definitions.TryAdd(definition) == false)
        {
            outError = QStringLiteral("Memory for the biome definitions could not be allocated.");
            return false;
        }
    }
    const QByteArray bytes = inputs.Recipe.toUtf8();
    procedural::BiomeClassificationRecipe recipe;
    if (procedural::TryReadBiomeRecipeSource(ToView(bytes), recipe, report) != procedural::BiomeStatus::Success)
    {
        outError = QStringLiteral("The biome recipe cannot be read. %1").arg(DescribeFinding(report.Failure));
        return false;
    }
    procedural::BiomeClassifier classifier;
    procedural::BiomeDiagnostics diagnostics;
    if (procedural::TryCreateBiomeClassifier(definitions.AsView(), recipe, classifier, diagnostics) !=
        procedural::BiomeStatus::Success)
    {
        outError = QStringLiteral("The biome recipe is not valid. %1").arg(DescribeFindings(diagnostics));
        return false;
    }
    procedural::BiomeClassificationFailure failure{};
    if (classifier.TryClassify(inoutResult.Fields,
                               inoutResult.Fields.GetDomainRegion(),
                               inoutResult.Classification,
                               failure) != procedural::BiomeClassificationStatus::Success)
    {
        outError = QStringLiteral("The biomes cannot be classified. %1 %2")
                       .arg(ToQString(failure.Message.View()), ToQString(failure.Repair.View()));
        return false;
    }
    return true;
}

[[nodiscard]] QString DescribeFailure(const procedural::HabitatFailure& failure)
{
    return QStringLiteral("%1 %2").arg(ToQString(failure.Message.View()), ToQString(failure.Repair.View()));
}

/// The first free ID of the form prefix_N.
template <typename EntryType>
[[nodiscard]] procedural::BiomeIdentifier MakeFreeId(std::string_view prefix, const Array<EntryType>& entries)
{
    procedural::BiomeIdentifier id{};
    for (usize number = 1; number <= entries.GetSize() + 1; ++number)
    {
        const QByteArray text = QStringLiteral("%1_%2").arg(ToQString(prefix)).arg(number).toUtf8();
        const bool isAssigned = id.TryAssign(ToView(text)) == foundation::StringStatus::Ok;
        LUDUS_ASSERT(isAssigned == true);
        static_cast<void>(isAssigned);
        bool isUsed = false;
        for (const EntryType& entry : entries)
        {
            isUsed = isUsed == true || entry.Id.GetView() == id.GetView();
        }
        if (isUsed == false)
        {
            break;
        }
    }
    return id;
}
} // namespace

procedural::HabitatSources HabitatPlanningResult::GetSources() const noexcept
{
    return
    {
        .ClassificationOrNull = HasClassification == true ? &Classification : nullptr,
        .WaterOrNull = HasWater == true ? &Water : nullptr,
        .CoverOrNull = nullptr,
    };
}

bool TryReadHabitatText(const QString& text, procedural::HabitatRecipe& outRecipe, QString& outError)
{
    const QByteArray bytes = text.toUtf8();
    procedural::BiomeSourceReport report;
    if (procedural::TryReadHabitatRecipeSource(ToView(bytes), outRecipe, report) != procedural::BiomeStatus::Success)
    {
        outError = QStringLiteral("The recipe cannot be read. %1").arg(DescribeFinding(report.Failure));
        return false;
    }
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the text, then its error.
bool TryWriteHabitatText(const procedural::HabitatRecipe& recipe, QString& outText, QString& outError)
{
    Array<uint8> bytes;
    if (procedural::TryWriteHabitatRecipeSource(recipe, bytes) != procedural::BiomeStatus::Success)
    {
        outError =
            QStringLiteral("The recipe holds a number or text that cannot be written. Correct it and try again.");
        return false;
    }
    outText = QString::fromUtf8(ToByteArray(bytes));
    return true;
}

bool TryPlanHabitat(const QString& text,
                    const HabitatBiomeInputs* biomesOrNull,
                    HabitatPlanningResult& inoutResult,
                    QString& outError)
{
    procedural::HabitatRecipe recipe;
    if (TryReadHabitatText(text, recipe, outError) == false)
    {
        return false;
    }
    procedural::BiomeDiagnostics diagnostics;
    if (procedural::TryCreateHabitatPlanner(recipe, inoutResult.Planner, diagnostics) !=
        procedural::BiomeStatus::Success)
    {
        outError = DescribeFindings(diagnostics);
        return false;
    }
    inoutResult.HasClassification = biomesOrNull != nullptr;
    if (biomesOrNull != nullptr && TryClassify(*biomesOrNull, inoutResult, outError) == false)
    {
        return false;
    }
    procedural::HabitatFailure failure{};
    inoutResult.HasWater = recipe.HasDrainageWater;
    procedural::HabitatSurvey survey;
    if ((recipe.HasDrainageWater == true &&
         procedural::TryBuildHabitatDrainageWater(inoutResult.Fields,
                                                  recipe.DrainageWater,
                                                  inoutResult.Water,
                                                  failure) != procedural::HabitatStatus::Success) ||
        inoutResult.Planner.TrySurvey(inoutResult.Fields,
                                      inoutResult.GetSources(),
                                      inoutResult.Fields.GetDomainRegion(),
                                      survey,
                                      failure) != procedural::HabitatStatus::Success ||
        inoutResult.Planner.TryPlan({&survey, 1}, inoutResult.Plan, failure) != procedural::HabitatStatus::Success)
    {
        outError = DescribeFailure(failure);
        return false;
    }
    return true;
}

QString MakeStarterHabitatText()
{
    procedural::HabitatRecipe recipe;
    QString text;
    QString error;
    const bool isWritten = TryReadHabitatText(ToQString(STARTER), recipe, error) == true &&
                           TryWriteHabitatText(recipe, text, error) == true;
    LUDUS_ASSERT(isWritten == true);
    static_cast<void>(isWritten);
    return text;
}

bool TryKeepHabitatSite(const HabitatPlanningResult& result, usize site, procedural::HabitatRecipe& inoutRecipe)
{
    const procedural::HabitatSite& source = result.Plan.GetSites()[site];
    if (source.IsAuthored == true || inoutRecipe.AuthoredSites.GetSize() >= procedural::MAX_HABITAT_AUTHORED_SITES)
    {
        return false;
    }
    procedural::HabitatAuthoredSite authored{};
    authored.Id = MakeFreeId("site", inoutRecipe.AuthoredSites);
    authored.Species = result.Plan.GetSpecies()[source.Species].Id;
    authored.Site = result.Plan.GetRules()[source.Rule].Id;
    authored.XMetres = source.PositionMetres.XMetres;
    authored.ZMetres = source.PositionMetres.ZMetres;
    return inoutRecipe.AuthoredSites.TryAdd(authored);
}

bool TryRemoveHabitatSite(const HabitatPlanningResult& result, usize site, procedural::HabitatRecipe& inoutRecipe)
{
    const procedural::HabitatSite& source = result.Plan.GetSites()[site];
    if (source.IsAuthored == false)
    {
        for (const foundation::uint64 key : inoutRecipe.RemovedSites)
        {
            if (key == source.Key)
            {
                return false;
            }
        }
        return inoutRecipe.RemovedSites.GetSize() < procedural::MAX_HABITAT_REMOVED_SITES &&
               inoutRecipe.RemovedSites.TryAdd(source.Key) == true;
    }
    for (usize i = 0; i < inoutRecipe.AuthoredSites.GetSize(); ++i)
    {
        if (inoutRecipe.AuthoredSites[i].Id.GetView() == source.AuthoredId.GetView())
        {
            inoutRecipe.AuthoredSites.RemoveAt(i);
            return true;
        }
    }
    return false;
}

bool TryAddHabitatBarrier(const procedural::HabitatPoint& start,
                          const procedural::HabitatPoint& end,
                          procedural::HabitatRecipe& inoutRecipe)
{
    if ((start.XMetres == end.XMetres && start.ZMetres == end.ZMetres) ||
        inoutRecipe.Barriers.GetSize() >= procedural::MAX_HABITAT_BARRIERS)
    {
        return false;
    }
    procedural::HabitatBarrier barrier{};
    barrier.Id = MakeFreeId("barrier", inoutRecipe.Barriers);
    return barrier.Points.TryAdd(start) == true && barrier.Points.TryAdd(end) == true &&
           inoutRecipe.Barriers.TryAdd(barrier) == true;
}

bool TryAddHabitatNoSpawn(const procedural::HabitatPoint& start,
                          const procedural::HabitatPoint& end,
                          procedural::HabitatRecipe& inoutRecipe)
{
    if (start.XMetres == end.XMetres || start.ZMetres == end.ZMetres ||
        inoutRecipe.NoSpawn.GetSize() >= procedural::MAX_HABITAT_NO_SPAWN_REGIONS)
    {
        return false;
    }
    procedural::HabitatNoSpawnRegion region{};
    region.Id = MakeFreeId("no_spawn", inoutRecipe.NoSpawn);
    region.MinimumXMetres = math::Min(start.XMetres, end.XMetres);
    region.MinimumZMetres = math::Min(start.ZMetres, end.ZMetres);
    region.MaximumXMetres = math::Max(start.XMetres, end.XMetres);
    region.MaximumZMetres = math::Max(start.ZMetres, end.ZMetres);
    return inoutRecipe.NoSpawn.TryAdd(region);
}
} // namespace ludus::editor
