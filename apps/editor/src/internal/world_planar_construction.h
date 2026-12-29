#pragma once

// The authored operation table of a planar screen, for owners that evaluate it themselves (issue 4217).

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
/// Read and check the operation table of a construction without evaluating it.
/// @param screen Value of WORLD_PLANAR_SCREEN.
/// @param outNodes Receives the table.
/// @param outConstruction Written only on success, with the budgets of publication. It borrows outNodes.
/// @param outError Names the node and its repair on failure.
[[nodiscard]] bool ReadWorldPlanarConstruction(const QJsonObject& screen,
                                               foundation::Array<foundation::geometry::PlanarNode>& outNodes,
                                               foundation::geometry::PlanarConstruction& outConstruction,
                                               QString& outError);
} // namespace ludus::editor
