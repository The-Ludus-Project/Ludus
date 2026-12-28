#include "internal/voxel_asset_usage.h"

#include "internal/builtin_world.h"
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

/// Folders that hold generated output, dependencies or tool state, as the Project Explorer skips them.
[[nodiscard]] bool IsSkippedFolder(const QString& name)
{
    return name == QLatin1StringView("out") || name == QLatin1StringView("build") ||
           name == QLatin1StringView("node_modules");
}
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
    QStringList pending{projectRoot};
    int32 entryCount = 0;
    int64 readBytes = 0;
    while (pending.isEmpty() == false)
    {
        const QDir folder(pending.takeLast());
        const QFileInfoList entries =
            folder.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoSymLinks | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo& entry : entries)
        {
            ++entryCount;
            if (entryCount > MAX_SCAN_ENTRIES)
            {
                usage.IsComplete = false;
                pending.clear();
                break;
            }
            if (entry.isDir() == true)
            {
                if (IsSkippedFolder(entry.fileName()) == false)
                {
                    pending.append(entry.filePath());
                }
                continue;
            }
            if (entry.fileName().endsWith(WORLD_EXTENSION, Qt::CaseInsensitive) == false ||
                entry.absoluteFilePath() == openWorldPath)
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
            const QJsonObject world = QJsonDocument::fromJson(file.readAll()).object();
            if (CountVoxelAssetEntities(world, asset) > 0)
            {
                usage.Worlds.append(root.relativeFilePath(entry.filePath()));
            }
        }
    }
    usage.Worlds.sort();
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
