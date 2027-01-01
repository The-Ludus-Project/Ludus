#include "internal/voxel_asset_usage.h"

#include "internal/builtin_world.h"
#include "internal/project_file_list.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

namespace ludus::editor
{
namespace
{
using namespace foundation;

constexpr QLatin1StringView WORLD_EXTENSION{".world.json"};
/// Entries and World bytes one scan reads on the GUI thread before it reports an incomplete result.
constexpr int32 MAX_SCAN_ENTRIES = 16384;
constexpr int64 MAX_SCAN_BYTES = int64{32} * 1024 * 1024;
/// Numbered names tried before giving up on a free one.
constexpr int32 MAX_SIBLING_NAMES = 1000;
} // namespace

int32 CountVoxelAssetEntities(const QJsonObject& world, const QString& asset)
{
    int32 count = 0;
    for (const QJsonValue entity : world.value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject components = entity.toObject().value(QStringLiteral("components")).toObject();
        if (components.value(GetVoxelComponentId()).toObject().value(QStringLiteral("asset")).toString() == asset)
        {
            ++count;
        }
    }
    return count;
}

VoxelAssetUsage FindVoxelAssetUsage(const QString& projectRoot, const QString& asset, const QString& openWorldPath)
{
    VoxelAssetUsage usage;
    if (projectRoot.isEmpty() == true || asset.isEmpty() == true)
    {
        return usage;
    }
    const QDir root(projectRoot);
    const ProjectFileList worlds =
        ListProjectFiles(projectRoot, {QString::fromLatin1(WORLD_EXTENSION)}, MAX_SCAN_ENTRIES);
    usage.IsComplete = worlds.IsComplete;
    int64 readBytes = 0;
    for (const QString& world : worlds.Paths)
    {
        const QFileInfo entry(root.absoluteFilePath(world));
        if (entry.filePath() == openWorldPath)
        {
            continue;
        }
        QFile file(entry.filePath());
        if (entry.size() > WorldDocument::MAX_BYTES || entry.size() > MAX_SCAN_BYTES - readBytes ||
            file.open(QIODevice::ReadOnly) == false)
        {
            usage.IsComplete = false;
            continue;
        }
        readBytes += entry.size();
        if (CountVoxelAssetEntities(QJsonDocument::fromJson(file.readAll()).object(), asset) > 0)
        {
            usage.Worlds.append(world);
        }
    }
    return usage;
}

QString
FindFreeSiblingPath(const QString& projectRoot, const QString& asset, const QString& suffix, const QString& extension)
{
    const QString base =
        asset.endsWith(extension, Qt::CaseInsensitive) == true ? asset.chopped(extension.size()) : asset;
    for (int32 number = 1; number <= MAX_SIBLING_NAMES; ++number)
    {
        const QString candidate =
            base + suffix + (number == 1 ? QString() : QStringLiteral("-%1").arg(number)) + extension;
        const QFileInfo info(QDir(projectRoot).filePath(candidate));
        if (info.exists() == false && info.isSymLink() == false)
        {
            return candidate;
        }
    }
    return {};
}
} // namespace ludus::editor
