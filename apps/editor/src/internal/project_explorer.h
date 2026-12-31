#pragma once

// ProjectExplorer: the Project Explorer tool window (private editor header, not installed).
//
// A tree of the open project's documents: project settings, worlds,
// render graphs, shaders, scripts, sequences, audio and content. Activating an item asks the
// shell to open the matching document; context-menu actions also go through the shell.
// The explorer never opens, edits or writes files itself. The tree is a bounded snapshot of the project folder,
// refreshed on project changes, saves and explicit Refresh. Symbolic links, hidden folders and build output folders are
// not scanned.

#include <ludus/foundation/base/types.h>

#include <QString>
#include <QStringList>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QMenu;
class QPoint;
class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Kind of a Project Explorer item; it selects the document the shell opens.
enum class ProjectItemKind : foundation::uint8
{
    Folder,
    ProjectSettings,
    World,
    RenderGraph,
    Shader,
    Scripts,
    Sequence,
    Audio,
    Content,
    Configuration,
};

/// File operation requested by the tree; the shell owns validation, prompts and writes.
enum class ProjectItemAction : foundation::uint8
{
    Create,
    AddExisting,
    CreateSound,
    CreateMusic,
    Duplicate,
    Remove,
    Restore,
    /// Rename or move a shader file inside its render-graph package draft, so its references follow it.
    RenameOrMove,
};

/// Most project files one scan lists; the tree says when a project has more.
inline constexpr foundation::int32 MAX_PROJECT_EXPLORER_FILES = 4096;
/// Deepest folder level below the project root that a scan enters.
inline constexpr foundation::int32 MAX_PROJECT_EXPLORER_DEPTH = 12;

/// Project Explorer tool window. UI-thread only.
class ProjectExplorer final : public QWidget
{
    Q_OBJECT
public:
    explicit ProjectExplorer(QWidget* parentOrNull = nullptr);

    /// Show the project rooted at root (its source folder) under name; an empty root
    /// shows only the project-independent items. Rescans immediately.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the root path and display name are distinct.
    void SetProject(const QString& root, const QString& name);
    /// Rescan the current project folder. Selection, expansion, the current row and the scrolled place stay with
    /// their files; when the top row's file is gone, the next visible row that remains takes its place.
    void Refresh();
    /// Expand a resource category and give its project search field keyboard focus.
    void RevealCategory(ProjectItemKind kind);
    /// Absolute paths of the listed files of one kind, in tree order.
    [[nodiscard]] QStringList GetFiles(ProjectItemKind kind) const;
    /// Activate the item for kind and path (empty path for document items such as
    /// Scripts), exactly like a double-click. False when no such item is listed.
    bool ActivateItem(ProjectItemKind kind, const QString& path);

Q_SIGNALS:
    /// The user asked to open an item. path is absolute for file items, else empty.
    void OpenRequested(ludus::editor::ProjectItemKind kind, const QString& path);
    /// Create/import targets a category; duplicate targets one absolute file path.
    void
    ActionRequested(ludus::editor::ProjectItemAction action, ludus::editor::ProjectItemKind kind, const QString& path);
    /// Move selected files to recovery. Only an explicit folder action on one graph requests its whole directory.
    void
    RemoveRequested(ludus::editor::ProjectItemKind kind, const QStringList& paths, bool shouldRemoveFolder = false);
    /// The user asked to open a World file (absolute `path`) as JSON text in a code tab,
    /// where its asset and entity references complete and open.
    void OpenAsTextRequested(const QString& path);

private:
    [[nodiscard]] QTreeWidgetItem*
    addItem(QTreeWidgetItem* parentOrNull, const QString& text, ProjectItemKind kind, const QString& path);
    /// Tree folders that receive each kind of scanned file.
    struct ScanFolders final
    {
        QTreeWidgetItem* Worlds;
        QTreeWidgetItem* RenderGraphs;
        QTreeWidgetItem* Shaders;
        QTreeWidgetItem* Scripts;
        QTreeWidgetItem* Sequences;
    };
    void scan(const ScanFolders& folders);
    void showContextMenu(const QPoint& position);
    void populateAddMenu(QMenu* menu, ProjectItemKind kind);
    void requestSelectedAction(ProjectItemAction action);
    [[nodiscard]] QStringList getRemovalPaths(ProjectItemKind kind) const;
    /// Hide the documents the search does not match, and say so in the status when it matches none.
    void applyFilter();
    void activate(const QTreeWidgetItem* item);

    QString mRoot;
    QString mName;
    /// What the last scan says about the listing: no project, or more documents than it lists. Empty otherwise.
    QString mScanNotice;
    QLineEdit* mFilter;
    QTreeWidget* mTree;
    QLabel* mStatus;
};
} // namespace ludus::editor
