#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QSet>
#include <QString>

namespace ludus::editor
{
class WorldDocument;
struct RenderScene;

/// Voxel Grids of one prepared World that Play collides with cell by cell.
struct WorldPlayVoxels final
{
    QSet<QString> Entities; ///< Keys of the grids' entities. Their drawn meshes are not Static Colliders of their own.
    QJsonArray Grids;       ///< Snapshot records, in the order of Cells.
    QByteArray Cells;       ///< Cooked LUVOX assets, one after another.
};

/// Collect every Voxel Grid with a Static Collider for the Play snapshot. A grid without one is only drawn.
/// @param root Canonical project root that asset paths are relative to.
/// @param relativeWorld World path named in messages.
/// @param authored The World's own extracted scene, before it is merged with its imports.
/// @param outVoxels Replaced on success.
/// @param outError Names the grid and the repair on failure.
[[nodiscard]] bool EncodeWorldPlayVoxels(const QString& root,
                                         const QString& relativeWorld,
                                         const WorldDocument& world,
                                         const RenderScene& authored,
                                         WorldPlayVoxels& outVoxels,
                                         QString& outError);
} // namespace ludus::editor
