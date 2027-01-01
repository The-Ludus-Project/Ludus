#pragma once

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QFileInfo>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Result of a copy or recovery move; Path is preserved on failure, Error describes a failure.
struct ProjectFileResult final
{
    QString Path;
    QString Error;
};

/// Snapshot of one removal. Paths are project-relative, parents before children.
struct ProjectRemoval final
{
    QString Name;
    QStringList Files;
    QStringList Directories;
    QString WholeFolder;
    QString Error;
};

/// Bounded authored-file operations, called on the UI thread after document-owner checks.
/// No operation overwrites existing destinations or follows project child symlinks.
class ProjectFiles final
{
public:
    /// Maximum bytes copied by one file or render-graph package operation.
    static constexpr foundation::int64 MAX_COPY_BYTES = foundation::int64{64} * 1024 * 1024;
    /// Maximum entries and nesting inspected in one package copy.
    static constexpr foundation::int32 MAX_COPY_ENTRIES = 4096;
    static constexpr foundation::int32 MAX_COPY_DEPTH = 12;

    /// True for an existing regular file inside root, without child symlink components.
    [[nodiscard]] static bool IsProjectFile(const QString& root, const QString& path);
    /// Read at most maximum bytes from a regular project file, with no child symlinks.
    [[nodiscard]] static bool
    Read(const QString& root, const QString& path, foundation::int64 maximum, QByteArray& outBytes, QString& outError);
    /// Create a new relative file. Parents must exist. Preserve destination on failure.
    [[nodiscard]] static bool
    Create(const QString& root, const QString& relative, const QByteArray& bytes, QString& outError);
    /// Copy a regular external source into an existing project folder, without overwrite.
    [[nodiscard]] static bool
    Add(const QString& root, const QString& source, const QString& relative, QString& outError);
    /// Copy a file beside itself, or its whole containing package for a render graph.
    /// name is a leaf file/folder name. Root-level graphs copy only the graph file.
    /// outResult.Path is set only on success. Relative references in single-file copies stay shared.
    [[nodiscard]] static bool Duplicate(const QString& root,
                                        const QString& source,
                                        const QString& name,
                                        bool shouldCopyPackage,
                                        ProjectFileResult& outResult);
    /// Move one file to a unique directory under .ludus-trash. References are never rewritten.
    /// outResult.Path receives the recoverable file's location only on success.
    [[nodiscard]] static bool Remove(const QString& root, const QString& source, ProjectFileResult& outResult);
    /// Move files together, preserving their relative paths in one recovery folder.
    /// A failed move rolls back prior moves. An interrupted rollback reports the recovery folder.
    /// On success Path holds the recovered file for one source or the folder for multiple sources.
    [[nodiscard]] static bool Remove(const QString& root, const QStringList& sources, ProjectFileResult& outResult);
    /// Return the absolute containing folder for a local graph, or empty for invalid or project-root selections.
    [[nodiscard]] static QString GetRenderGraphFolder(const QString& root, const QString& graph);
    /// Revalidate the selected graph and rename its entire folder into recovery without traversing its contents.
    /// On success Path holds the recoverable folder. No references are rewritten.
    [[nodiscard]] static bool
    RemoveRenderGraphFolder(const QString& root, const QString& graph, ProjectFileResult& outResult);

    /// Return local removal directories newest first. Never follow a redirected history.
    [[nodiscard]] static QFileInfoList GetRemovals(const QString& root, QString& outError);
    /// Inspect one removal without following child links. An error disables restoration.
    [[nodiscard]] static ProjectRemoval InspectRemoval(const QString& root, const QString& name);
    /// Recheck the snapshot and all destinations before moving. Roll back earlier moves on failure.
    [[nodiscard]] static bool Restore(const QString& root, const ProjectRemoval& removal, QString& outError);

private:
    [[nodiscard]] static bool moveToRecovery(const QString& root,
                                             const QStringList& relativePaths,
                                             bool shouldMoveFolder,
                                             ProjectFileResult& outResult);
};
} // namespace ludus::editor
