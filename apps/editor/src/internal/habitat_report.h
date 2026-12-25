#pragma once

// Plain-language results of Tools > Wildlife Habitat: why ground, sites and corridors are present, limited or absent.

#include "internal/habitat_planning.h"

#include <QList>
#include <QString>

namespace ludus::editor
{
/// What a result line refers to.
enum class HabitatReportSubject : foundation::uint8
{
    Summary,  ///< A species, area or rule; nothing to select on the map.
    Site,     ///< Index into HabitatPlan::GetSites().
    Corridor, ///< Index into HabitatPlan::GetCorridors().
};

/// One line of the results.
struct HabitatReportLine final
{
    HabitatReportSubject Subject = HabitatReportSubject::Summary; ///< What the line refers to.
    foundation::usize Index = 0;                                  ///< Index of a site or corridor.
    QString Text;                                                 ///< Description with its reason and next step.
};

/// Every result of one species, from its habitat to its corridors.
[[nodiscard]] QList<HabitatReportLine> DescribeHabitat(const HabitatPlanningResult& result, foundation::usize species);

/// Explain the scores of the planning node nearest to a position.
/// @return The explanation, or the reason the position has none.
[[nodiscard]] QString DescribeHabitatNode(const HabitatPlanningResult& result,
                                          foundation::usize species,
                                          const content::procedural::HabitatPoint& positionMetres);
} // namespace ludus::editor
