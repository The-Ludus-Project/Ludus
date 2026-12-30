#include "internal/habitat_report.h"

#include "internal/biome_files.h"

#include <QStringList>

namespace ludus::editor
{
namespace
{
namespace procedural = content::procedural;
using foundation::float64;
using foundation::uint32;
using foundation::usize;

[[nodiscard]] QString FormatPercent(uint32 units)
{
    constexpr float64 PERCENT = 100.0;
    return QStringLiteral("%1%")
        .arg(static_cast<float64>(units) / static_cast<float64>(procedural::HABITAT_SCORE_UNITS) * PERCENT, 0, 'f', 0);
}

[[nodiscard]] QString FormatPosition(const procedural::HabitatPoint& position)
{
    return QStringLiteral("(%1, %2) m").arg(position.XMetres, 0, 'f', 1).arg(position.ZMetres, 0, 'f', 1);
}

[[nodiscard]] QString FormatLength(float64 metres)
{
    return QStringLiteral("%1 m").arg(metres, 0, 'f', 0);
}

/// The factors that keep nodes below a minimum, and those that had no input.
[[nodiscard]] QString DescribeLimits(const procedural::HabitatScoreSummary& summary)
{
    QStringList limits;
    QStringList unbound;
    for (const procedural::HabitatFactorCount& count : summary.Factors)
    {
        const QString name = ToQString(procedural::GetHabitatFactorName(count.Factor));
        if (count.Factor.IsBound == false)
        {
            unbound.append(name);
        }
        else if (count.LimitedNodes > 0)
        {
            limits.append(QStringLiteral("%1 (%2 nodes)").arg(name).arg(count.LimitedNodes));
        }
    }
    QString text;
    if (limits.isEmpty() == false)
    {
        text += QStringLiteral(" Limited by %1.").arg(limits.join(QStringLiteral(", ")));
    }
    if (unbound.isEmpty() == false)
    {
        text += QStringLiteral(" Ignored without an input: %1.").arg(unbound.join(QStringLiteral(", ")));
    }
    return text;
}

[[nodiscard]] QString DescribeSpecies(const procedural::HabitatPlan& plan,
                                      const procedural::HabitatSpeciesSummary& species)
{
    QString text = QStringLiteral("%1 of %2 nodes suit %3: %4 reach a refuge, %5 do not, %6 lie in no-spawn regions.")
                       .arg(species.Habitat.SuitableNodes)
                       .arg(plan.GetLattice().GetNodeCount())
                       .arg(ToQString(species.Id.GetView()))
                       .arg(species.ReachableNodes)
                       .arg(species.DisconnectedNodes)
                       .arg(species.Habitat.NoSpawnNodes);
    text += DescribeLimits(species.Habitat);
    text += QStringLiteral(" Population limit %1").arg(species.PopulationLimit);
    text += species.IsLimitedByMaximum == true ? QStringLiteral(", the authored maximum.") : QStringLiteral(".");
    return text;
}

[[nodiscard]] QString DescribeGroup(const procedural::HabitatPlan& plan, const procedural::HabitatGroup& group)
{
    const QString place = QStringLiteral("Area from %1, %2 nodes")
                              .arg(FormatPosition(plan.GetLattice().GetSamplePosition(group.Anchor)))
                              .arg(group.EligibleNodes);
    if (group.HasRefuge == true)
    {
        return QStringLiteral("%1: supports %2, limited by %3 capacity in %4.")
            .arg(place)
            .arg(group.PopulationLimit)
            .arg(ToQString(procedural::GetHabitatSiteKindName(group.LimitKind)),
                 ToQString(procedural::GetBiomeSeasonName(group.LimitSeason)));
    }
    if (group.Barrier != procedural::HABITAT_NO_INDEX)
    {
        return QStringLiteral("%1: suitable but disconnected. Barrier %2 cuts it off from every refuge.")
            .arg(place, ToQString(plan.GetBarriers()[group.Barrier].GetView()));
    }
    return QStringLiteral("%1: suitable but disconnected. Slopes or water separate it from every refuge; author a "
                          "refuge in it to use it.")
        .arg(place);
}

/// The recipe's source of a planned rule.
[[nodiscard]] const procedural::HabitatSiteRule& FindRuleSource(const HabitatPlanningResult& result,
                                                                const procedural::HabitatRuleSummary& rule)
{
    const foundation::Array<procedural::HabitatSiteRule>& sources =
        result.Planner.GetRecipe().Species[rule.Species].Sites;
    usize index = 0;
    while (index + 1 < sources.GetSize() && sources[index].Id.GetView() != rule.Id.GetView())
    {
        ++index;
    }
    return sources[index];
}

[[nodiscard]] QString DescribeRule(const HabitatPlanningResult& result, const procedural::HabitatRuleSummary& rule)
{
    const procedural::HabitatPlan& plan = result.Plan;
    const QString name = QStringLiteral("%1 (%2)").arg(ToQString(rule.Id.GetView()),
                                                       ToQString(procedural::GetHabitatSiteKindName(rule.Kind)));
    if (rule.AuthoredSites + rule.ProposedSites > 0)
    {
        // Spacing also rejects ground that scores as well as the site it is near, or better than an authored one, so
        // name the authored limits rather than rank the two.
        const procedural::HabitatSiteRule& source = FindRuleSource(result, rule);
        return QStringLiteral("%1: %2 authored and %3 proposed sites; %4 removed, %5 closer than spacing_metres (%6 m) "
                              "to a site already placed, %7 over maximum_sites (%8).%9")
            .arg(name)
            .arg(rule.AuthoredSites)
            .arg(rule.ProposedSites)
            .arg(rule.RemovedSites)
            .arg(rule.TooCloseCandidates)
            .arg(source.SpacingMetres)
            .arg(rule.OverLimitCandidates)
            .arg(source.MaximumSites)
            .arg(DescribeLimits(rule.Ground));
    }
    if (rule.Ground.SuitableNodes > 0)
    {
        return QStringLiteral("%1: no site. %2 nodes suit it, but %3 lie in no-spawn regions and %4 proposals are "
                              "removed.")
            .arg(name)
            .arg(rule.Ground.SuitableNodes)
            .arg(rule.Ground.NoSpawnNodes)
            .arg(rule.RemovedSites);
    }
    return QStringLiteral("%1: no site. The best ground scores %2 at %3, and the rule needs %4.%5")
        .arg(name,
             FormatPercent(rule.Ground.Best.Units),
             FormatPosition(plan.GetLattice().GetSamplePosition(rule.Ground.BestSample)),
             FormatPercent(rule.Ground.MinimumUnits),
             DescribeLimits(rule.Ground));
}

[[nodiscard]] QString DescribeSite(const procedural::HabitatPlan& plan, const procedural::HabitatSite& site)
{
    const procedural::HabitatSiteKeyText key = procedural::GetHabitatSiteKeyText(site.Key);
    QString text =
        QStringLiteral("%1 at %2: %3, score %4, capacity %5, key %6.")
            .arg(ToQString(plan.GetRules()[site.Rule].Id.GetView()),
                 FormatPosition(site.PositionMetres),
                 site.IsAuthored == true ? QStringLiteral("authored as %1").arg(ToQString(site.AuthoredId.GetView()))
                                         : QStringLiteral("proposed"),
                 FormatPercent(site.Score.Units))
            .arg(site.Capacity)
            .arg(ToQString(key.GetView()));
    if (site.Score.Limit != procedural::HABITAT_NO_FACTOR)
    {
        const procedural::HabitatFactor& limit = plan.GetRules()[site.Rule].Ground.Factors[site.Score.Limit].Factor;
        text += QStringLiteral(" Limited by %1.").arg(ToQString(procedural::GetHabitatFactorName(limit)));
    }
    if (site.Capacity == 0)
    {
        text += QStringLiteral(" Its ground supports no animal. Raise radius_metres or density_per_hectare.");
    }
    if (site.IsSuitable == false)
    {
        text += QStringLiteral(" Its ground no longer suits the rule.");
    }
    if (site.IsConnected == false)
    {
        text += QStringLiteral(" No refuge can be reached from it.");
    }
    return text;
}

[[nodiscard]] QString DescribeUnresolved(const procedural::HabitatCorridor& corridor)
{
    switch (corridor.Reason)
    {
        case procedural::HabitatCorridorReason::NoSite:
            return QStringLiteral("a rule it joins has no site. Widen that rule or author a site.");
        case procedural::HabitatCorridorReason::Barrier:
            return QStringLiteral("no route leads around it. Leave a gap in the barrier, or accept the separation.");
        case procedural::HabitatCorridorReason::Ground:
            return QStringLiteral("slopes or water separate the sites. Raise the slope limit, let the species cross "
                                  "water, or author a nearer site.");
        case procedural::HabitatCorridorReason::TooLong:
            return QStringLiteral("the route is %1 long and the limit is %2. Raise maximum_length_metres or author a "
                                  "nearer site.")
                .arg(FormatLength(corridor.Route.LengthMetres), FormatLength(corridor.MaximumLengthMetres));
        case procedural::HabitatCorridorReason::None:
            break;
    }
    return {};
}

[[nodiscard]] QString DescribeCorridor(const procedural::HabitatPlan& plan, const procedural::HabitatCorridor& corridor)
{
    QString text = QStringLiteral("%1 (%2)").arg(ToQString(corridor.Rule.GetView()),
                                                 ToQString(procedural::GetBiomeSeasonName(corridor.Season)));
    if (corridor.FromSite != procedural::HABITAT_NO_INDEX)
    {
        text += QStringLiteral(" from %1").arg(FormatPosition(plan.GetSites()[corridor.FromSite].PositionMetres));
    }
    text += QStringLiteral(": %1").arg(ToQString(procedural::GetHabitatCorridorStatusName(corridor.Status)));
    if (corridor.Status != procedural::HabitatCorridorStatus::Unresolved)
    {
        text += QStringLiteral(", %1 to %2")
                    .arg(FormatLength(corridor.Route.LengthMetres),
                         FormatPosition(plan.GetSites()[corridor.Route.ToSite].PositionMetres));
    }
    text += QStringLiteral(".");
    if (corridor.Barrier != procedural::HABITAT_NO_INDEX)
    {
        text += QStringLiteral(" Barrier %1 crosses the direct %2 route at %3.")
                    .arg(ToQString(plan.GetBarriers()[corridor.Barrier].GetView()),
                         FormatLength(corridor.BlockedRoute.LengthMetres),
                         FormatPosition(corridor.CrossingMetres));
    }
    if (corridor.Status == procedural::HabitatCorridorStatus::Unresolved)
    {
        text += QStringLiteral(" Unresolved: %1").arg(DescribeUnresolved(corridor));
    }
    return text;
}

[[nodiscard]] QString
DescribeFactor(const HabitatPlanningResult& result, const procedural::HabitatInspectedScore& score, usize index)
{
    constexpr int PRECISION = 4;
    const procedural::HabitatInspectedFactor& factor = score.Factors[index];
    const QString name = ToQString(procedural::GetHabitatFactorName(factor.Factor));
    if (factor.Factor.IsBound == false)
    {
        return QStringLiteral("  %1: no input, ignored").arg(name);
    }
    QString text = QStringLiteral("  %1").arg(name);
    if (factor.Factor.Source != procedural::HabitatFactorSource::Biome)
    {
        text += QStringLiteral(" = %1").arg(factor.Value, 0, 'g', PRECISION);
    }
    if (factor.Factor.Source == procedural::HabitatFactorSource::WaterDistance)
    {
        text += QStringLiteral(" m");
    }
    if (factor.Factor.Source == procedural::HabitatFactorSource::Field &&
        result.Fields.GetDescriptor(factor.Factor.Channel).Units == procedural::EnvironmentFieldUnits::RiseOverRun)
    {
        text += QStringLiteral(" rise per run");
    }
    text += QStringLiteral(": suitability %1").arg(factor.Suitability, 0, 'f', 2);
    text += factor.IsNeutralFallback == true ? QStringLiteral(" (neutral value, no source)") : QString();
    text += score.Score.Limit == index ? QStringLiteral(" ← limit") : QString();
    return text;
}

void AppendScore(const HabitatPlanningResult& result,
                 const procedural::HabitatInspectedScore& score,
                 bool isSite,
                 QStringList& inoutLines)
{
    inoutLines.append(
        QStringLiteral("%1: score %2, %3 (needs %4)")
            .arg(ToQString(score.Id.GetView()),
                 FormatPercent(score.Score.Units),
                 score.Score.Units >= score.MinimumUnits ? QStringLiteral("suitable") : QStringLiteral("unsuitable"),
                 FormatPercent(score.MinimumUnits)));
    for (usize i = 0; i < score.Factors.GetSize(); ++i)
    {
        // A site repeats a factor of its species only where that factor is the limit.
        if (isSite == false || score.Factors[i].Factor.IsSiteFactor == true || score.Score.Limit == i)
        {
            inoutLines.append(DescribeFactor(result, score, i));
        }
    }
}
} // namespace

QList<HabitatReportLine> DescribeHabitat(const HabitatPlanningResult& result, usize species)
{
    const procedural::HabitatPlan& plan = result.Plan;
    QList<HabitatReportLine> lines;
    if (species >= plan.GetSpecies().GetSize())
    {
        return lines;
    }
    const auto add = // ludus-style: inferred-type: closure
        [&lines](HabitatReportSubject subject, usize index, const QString& text) {
            lines.append({ .Subject = subject, .Index = index, .Text = text });
        };
    add(HabitatReportSubject::Summary, 0, DescribeSpecies(plan, plan.GetSpecies()[species]));
    for (const procedural::HabitatGroup& group : plan.GetGroups())
    {
        if (group.Species == species)
        {
            add(HabitatReportSubject::Summary, 0, DescribeGroup(plan, group));
        }
    }
    for (usize rule = 0; rule < plan.GetRules().GetSize(); ++rule)
    {
        if (plan.GetRules()[rule].Species != species)
        {
            continue;
        }
        add(HabitatReportSubject::Summary, 0, DescribeRule(result, plan.GetRules()[rule]));
        for (usize site = 0; site < plan.GetSites().GetSize(); ++site)
        {
            if (plan.GetSites()[site].Rule == rule)
            {
                add(HabitatReportSubject::Site, site, DescribeSite(plan, plan.GetSites()[site]));
            }
        }
    }
    for (usize corridor = 0; corridor < plan.GetCorridors().GetSize(); ++corridor)
    {
        if (plan.GetCorridors()[corridor].Species == species)
        {
            add(HabitatReportSubject::Corridor, corridor, DescribeCorridor(plan, plan.GetCorridors()[corridor]));
        }
    }
    for (const foundation::uint64 key : plan.GetUnmatchedRemovals())
    {
        const procedural::HabitatSiteKeyText text = procedural::GetHabitatSiteKeyText(key);
        add(HabitatReportSubject::Summary,
            0,
            QStringLiteral("Removed site %1 matches no proposal. Delete it from removed_sites if it is no longer "
                           "needed.")
                .arg(ToQString(text.GetView())));
    }
    return lines;
}

QString
DescribeHabitatNode(const HabitatPlanningResult& result, usize species, const procedural::HabitatPoint& positionMetres)
{
    procedural::HabitatInspection inspection;
    procedural::HabitatFailure failure{};
    if (result.Planner.TryInspect(result.Fields, result.GetSources(), species, positionMetres, inspection, failure) !=
        procedural::HabitatStatus::Success)
    {
        return QStringLiteral("%1 %2").arg(ToQString(failure.Message.View()), ToQString(failure.Repair.View()));
    }
    const usize node = result.Plan.GetLattice().FindNearestNode(positionMetres.XMetres, positionMetres.ZMetres);
    QStringList lines;
    lines.append(QStringLiteral("Node %1: %2")
                     .arg(FormatPosition(inspection.PositionMetres),
                          ToQString(procedural::GetHabitatNodeStateName(result.Plan.GetNodes(species)[node].State))));
    if (inspection.NoSpawn.IsEmpty() == false)
    {
        lines.append(QStringLiteral("Inside no-spawn region %1").arg(ToQString(inspection.NoSpawn.GetView())));
    }
    AppendScore(result, inspection.Habitat, false, lines);
    for (const procedural::HabitatInspectedScore& site : inspection.Sites)
    {
        AppendScore(result, site, true, lines);
    }
    return lines.join(QLatin1Char('\n'));
}
} // namespace ludus::editor
