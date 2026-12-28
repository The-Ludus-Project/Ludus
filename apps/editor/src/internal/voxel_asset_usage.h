#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Which saved Worlds of a project draw one voxel asset.
struct VoxelAssetUsage final
{
    /// Project-relative World paths in name order.
    QStringList Worlds;
    /// False when a file could not be read or the scan reached its limits, so other Worlds may use the asset.
    bool IsComplete = true;
};

/// Number of entities in World JSON `world` whose Voxel Grid names the project-relative `asset`.
[[nodiscard]] foundation::int32 CountVoxelAssetEntities(const QJsonObject& world, const QString& asset);

/// Find the saved Worlds below `projectRoot` that use the project-relative `asset`, leaving out `openWorldPath`.
/// Skips hidden, build and dependency folders and symbolic links, and bounds the entries and bytes it reads.
[[nodiscard]] VoxelAssetUsage
FindVoxelAssetUsage(const QString& projectRoot, const QString& asset, const QString& openWorldPath);

/// A free project-relative path beside `asset` for another version of it: `blocks-copy.luvox`, then
/// `blocks-copy-2.luvox`. Empty when every candidate exists.
/// @param suffix Text between the base name and the number, such as "-copy".
[[nodiscard]] QString
FindFreeSiblingPath(const QString& projectRoot, const QString& asset, const QString& suffix, const QString& extension);
} // namespace ludus::editor
