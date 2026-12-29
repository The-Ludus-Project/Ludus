#pragma once

// The authored operation table of a planar screen, for owners that evaluate it themselves (issue 4217).

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
/// Work limit of one construction, so an expression that simplifies to a single slit stays bounded.
inline constexpr foundation::usize WORLD_PLANAR_SCREEN_INSTANCES = 4096;
/// Memory limit of one construction in bytes.
inline constexpr foundation::usize WORLD_PLANAR_SCREEN_BYTES = foundation::usize{4} * 1024 * 1024;

/// Typed table of an authored construction.
struct WorldPlanarConstruction final
{
    foundation::Array<foundation::geometry::PlanarNode> Nodes;
    foundation::usize Root = 0; ///< Index in Nodes.
    bool IsStrictSlitScreen = false;
};
/// Read the operation table of a construction without evaluating it.
/// @param screen Value of WORLD_PLANAR_SCREEN.
/// @param outConstruction Unchanged on failure.
/// @param outError Names the node and its repair on failure.
[[nodiscard]] bool
ReadWorldPlanarConstruction(const QJsonObject& screen, WorldPlanarConstruction& outConstruction, QString& outError);
} // namespace ludus::editor
