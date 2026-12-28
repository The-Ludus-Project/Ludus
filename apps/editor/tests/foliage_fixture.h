#pragma once

#include "internal/world_foliage_cook.h"

#include <ludus/content/foliage_cook/foliage_cook.h>
#include <ludus/foundation/base/types.h>

#include <QHash>
#include <QString>

namespace ludus::editor::tests
{
/// Persistent identity of a plant as text.
[[nodiscard]] inline QString DescribeFoliageKey(const content::foliage_cook::FoliageCandidateKey& key)
{
    return QStringLiteral("%1/%2/%3/%4").arg(key.Layer).arg(key.CellX).arg(key.CellZ).arg(key.Slot);
}

/// Exact transform of every cooked plant of a layer by its placement key, so two cooks compare plant by plant.
/// @param layerId Layer to describe, or zero for all of them.
[[nodiscard]] inline QHash<QString, QString> DescribeFoliagePlants(const WorldFoliageBuild& build,
                                                                   foundation::uint16 layerId)
{
    constexpr int EXACT_DIGITS = 9;
    QHash<QString, QString> plants;
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(build, layerId))
    {
        plants.insert(DescribeFoliageKey(plant.Key),
                      QStringLiteral("%1 %2 %3 %4")
                          .arg(static_cast<foundation::float64>(plant.PositionMesh.X), 0, 'g', EXACT_DIGITS)
                          .arg(static_cast<foundation::float64>(plant.PositionMesh.Y), 0, 'g', EXACT_DIGITS)
                          .arg(static_cast<foundation::float64>(plant.PositionMesh.Z), 0, 'g', EXACT_DIGITS)
                          .arg(static_cast<foundation::float64>(plant.Scale), 0, 'g', EXACT_DIGITS));
    }
    return plants;
}

/// Whether every plant that two cooks share by key stands at the same place with the same scale.
// The comparison is symmetric, so swapping the cooks changes nothing.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
[[nodiscard]] inline bool AreSharedPlantsEqual(const QHash<QString, QString>& before,
                                               const QHash<QString, QString>& after)
{
    for (QHash<QString, QString>::const_iterator plant = before.cbegin(); plant != before.cend(); ++plant)
    {
        if (after.contains(plant.key()) == true && after.value(plant.key()) != plant.value())
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::editor::tests
