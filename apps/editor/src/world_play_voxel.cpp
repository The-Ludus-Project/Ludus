#include "internal/world_play_voxel.h"

#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/math/transform.hpp>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonObject>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
using namespace foundation;
namespace format = content::scene_format;

QJsonArray EncodeFrame(const math::Affine3& frame)
{
    QJsonArray values;
    for (const math::Vector3& column : {frame.Columns[0], frame.Columns[1], frame.Columns[2], frame.Translation})
    {
        values.append(static_cast<float64>(column.X));
        values.append(static_cast<float64>(column.Y));
        values.append(static_cast<float64>(column.Z));
    }
    return values;
}

QString DescribeGrid(const WorldDocument& world, const QString& key)
{
    const QString name = world.Entity(key).value("name"_L1).toString();
    return name.isEmpty() == true ? key : name;
}
} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the project folder, then a World inside it.
bool EncodeWorldPlayVoxels(const QString& root,
                           const QString& relativeWorld,
                           const WorldDocument& world,
                           const RenderScene& authored,
                           WorldPlayVoxels& outVoxels,
                           QString& outError)
{
    const QSet<QString> colliders = GetWorldStaticColliderEntityIds(world);
    WorldPlayVoxels voxels;
    for (const PreviewVoxel& voxel : authored.Voxels)
    {
        if (colliders.contains(voxel.Id) == false)
        {
            continue;
        }
        if (voxels.Grids.size() >= static_cast<qsizetype>(format::MAX_PLAYABLE_VOXEL_GRIDS))
        {
            outError = QStringLiteral("%1: Play collides with at most %2 Voxel Grids. Remove Static Collider from the "
                                      "grids that nothing touches; Play still draws them.")
                           .arg(relativeWorld)
                           .arg(format::MAX_PLAYABLE_VOXEL_GRIDS);
            return false;
        }
        const QString path = world.Entity(voxel.Id)
                                 .value("components"_L1)
                                 .toObject()
                                 .value(GetVoxelComponentId())
                                 .toObject()
                                 .value("asset"_L1)
                                 .toString();
        QFile file(QDir(root).absoluteFilePath(path));
        const QByteArray bytes = file.open(QIODevice::ReadOnly) == true ? file.readAll() : QByteArray();
        if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256) != voxel.AssetSha256)
        {
            outError = QStringLiteral("%1: %2 changed while Play was prepared. Start Play again.")
                           .arg(DescribeGrid(world, voxel.Id), path);
            return false;
        }
        if (static_cast<usize>(voxels.Cells.size()) + static_cast<usize>(bytes.size()) >
            format::MAX_PLAYABLE_VOXEL_BYTES)
        {
            constexpr usize BYTES_PER_MEBIBYTE = usize{1024} * 1024;
            outError =
                QStringLiteral("%1: the colliding Voxel Grids need more than %2 MiB. Remove Static Collider from "
                               "%3 or another grid that nothing touches; Play still draws it.")
                    .arg(relativeWorld)
                    .arg(format::MAX_PLAYABLE_VOXEL_BYTES / BYTES_PER_MEBIBYTE)
                    .arg(DescribeGrid(world, voxel.Id));
            return false;
        }
        QJsonArray palette;
        for (const PreviewObject& object : authored.Objects)
        {
            if (object.Id == voxel.Id && object.IsVoxelChunkMesh == true)
            {
                palette.append(static_cast<int32>(object.VoxelPalette));
            }
        }
        voxels.Grids.append(QJsonObject{{"entity"_L1, voxel.Id},
                                        {"objectToWorld"_L1, EncodeFrame(voxel.Instance.ObjectToWorld)},
                                        {"bytes"_L1, bytes.size()},
                                        {"sha256"_L1, QString::fromLatin1(voxel.AssetSha256.toHex())},
                                        {"palette"_L1, palette}});
        voxels.Cells.append(bytes);
        voxels.Entities.insert(voxel.Id);
    }
    outVoxels = foundation::Move(voxels);
    return true;
}
} // namespace ludus::editor
