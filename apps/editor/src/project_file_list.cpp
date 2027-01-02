#include "internal/project_file_list.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QFileInfo>

namespace ludus::editor
{
namespace
{
/// Folders that hold generated output, dependencies or tool state, as the Project Explorer skips them.
[[nodiscard]] bool IsSkippedFolder(const QString& name)
{
    return name == QLatin1StringView("out") || name == QLatin1StringView("build") ||
           name == QLatin1StringView("node_modules");
}

[[nodiscard]] bool HasSuffix(const QString& name, const QStringList& suffixes)
{
    for (const QString& suffix : suffixes)
    {
        if (name.endsWith(suffix, Qt::CaseInsensitive) == true)
        {
            return true;
        }
    }
    return false;
}
} // namespace

ProjectFileList
ListProjectFiles(const QString& projectRoot, const QStringList& suffixes, foundation::int32 maximumEntries)
{
    ProjectFileList result;
    if (projectRoot.isEmpty() == true)
    {
        return result;
    }
    const QDir root(projectRoot);
    QStringList pending{projectRoot};
    foundation::int32 entryCount = 0;
    while (pending.isEmpty() == false)
    {
        const QDir folder(pending.takeLast());
        if (folder.isReadable() == false)
        {
            result.IsComplete = false;
            if (result.UnreadableFolder.isEmpty() == true)
            {
                result.UnreadableFolder = root.relativeFilePath(folder.path());
            }
            continue;
        }
        const QFileInfoList entries =
            folder.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoSymLinks | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo& entry : entries)
        {
            ++entryCount;
            if (entryCount > maximumEntries)
            {
                result.IsComplete = false;
                result.Paths.sort();
                return result;
            }
            if (entry.isDir() == true)
            {
                if (IsSkippedFolder(entry.fileName()) == false)
                {
                    pending.append(entry.filePath());
                }
            }
            else if (HasSuffix(entry.fileName(), suffixes) == true)
            {
                result.Paths.append(root.relativeFilePath(entry.filePath()));
            }
        }
    }
    result.Paths.sort();
    return result;
}
} // namespace ludus::editor
