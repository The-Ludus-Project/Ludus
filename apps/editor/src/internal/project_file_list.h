#pragma once

#include <ludus/foundation/base/types.h>

#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Authored files found below a project folder.
struct ProjectFileList final
{
    /// Paths relative to the project folder, in path order.
    QStringList Paths;
    /// False when the search stopped at its entry limit or could not read a folder, so other files may match.
    bool IsComplete = true;
    /// The first folder that could not be read, relative to the project; empty when every folder was.
    QString UnreadableFolder = {};
};

/// List the regular files below `projectRoot` whose names end with one of `suffixes`, ignoring case.
/// Skips hidden, build and dependency folders and symbolic links, as the Project Explorer does.
/// @param maximumEntries Files and folders inspected before the search stops. Call on any thread.
[[nodiscard]] ProjectFileList
ListProjectFiles(const QString& projectRoot, const QStringList& suffixes, foundation::int32 maximumEntries);
} // namespace ludus::editor
