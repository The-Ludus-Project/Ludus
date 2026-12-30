// Project Explorer requests are routed here; document owners retain drafts and creation/import semantics.
#include "internal/audio_workspace.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor_area.h"
#include "internal/content_browser.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/editor_files.h"
#include "internal/graph_bindings_document.h"
#include "internal/main_window.h"
#include "internal/project_explorer.h"
#include "internal/project_files.h"
#include "internal/project_restore.h"
#include "internal/render_graph_document.h"
#include "internal/renderer_workspace.h"
#include "internal/script_workspace.h"
#include "internal/world_workspace.h"

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 FILE_MESSAGE_MILLISECONDS = 12000;

[[nodiscard]] QString GetDefaultSuffix(ProjectItemKind kind)
{
    switch (kind)
    {
        case ProjectItemKind::World:
            return QStringLiteral(".world.json");
        case ProjectItemKind::RenderGraph:
            return QStringLiteral(".lurender.json");
        case ProjectItemKind::Shader:
            return QStringLiteral(".slang");
        case ProjectItemKind::Scripts:
            return QStringLiteral(".luau");
        default:
            return {};
    }
}

[[nodiscard]] bool IsInFolder(const QString& folder, const QString& path)
{
    return folder.isEmpty() == false && path.startsWith(folder + QLatin1Char('/'));
}

/// Include both snapshots so a draft cannot silently discard saved sources during removal.
[[nodiscard]] QStringList
GetAffectedGraphFiles(const RenderGraphDocument& graph, const QStringList& paths, const QString& folder)
{
    QStringList loaded;
    if (graph.IsLoaded() == false || graph.IsBuiltIn() == true)
    {
        return loaded;
    }
    const QDir package(graph.GetPackageRoot());
    QStringList files = graph.GetFiles() + graph.GetFiles(RenderGraphSource::Saved);
    files.removeDuplicates();
    for (const QString& file : files)
    {
        const QString path = package.filePath(file);
        if (IsInFolder(folder, path) == true || paths.contains(path) == true)
        {
            loaded.append(path);
        }
    }
    return loaded;
}
} // namespace

void MainWindow::changeProjectItem(ProjectItemAction action, ProjectItemKind kind, const QString& path)
{
    if (ProjectLayoutRoot_.isEmpty() == true || Controller_->Caps().CanEdit == false || Content_->Busy() == true ||
        AudioClosing_ == true)
    {
        statusBar()->showMessage(QStringLiteral("Project files cannot be changed while the project is busy."),
                                 FILE_MESSAGE_MILLISECONDS);
        return;
    }
    const QString root = ProjectLayoutRoot_;
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    const auto isCurrent = [this, root, epoch]() {
        return root == ProjectLayoutRoot_ && epoch == Controller_->State().ProjectEpoch &&
               Controller_->Caps().CanEdit == true && Content_->Busy() == false && AudioClosing_ == false;
    };
    if (action == ProjectItemAction::Restore)
    {
        ProjectRestoreDialog dialog(root, this);
        if (dialog.exec() != QDialog::Accepted || isCurrent() == false)
        {
            return;
        }
        QString error;
        const bool isRestored = ProjectFiles::Restore(root, dialog.GetRemoval(), error);
        mProjectExplorer->Refresh();
        if (isRestored == false)
        {
            QMessageBox warning(QMessageBox::Warning,
                                QStringLiteral("Cannot restore project files"),
                                error,
                                QMessageBox::Ok,
                                this);
            warning.setTextFormat(Qt::PlainText);
            warning.exec();
            return;
        }
#if defined(Q_OS_WASM)
        MarkBrowserEdited();
#endif
        statusBar()->showMessage(QStringLiteral("Restored the removed files to their original paths."),
                                 FILE_MESSAGE_MILLISECONDS);
        return;
    }
    if (kind == ProjectItemKind::Audio || kind == ProjectItemKind::Content)
    {
        // Content publication is catalog-aware, bounded and asynchronous; never raw-copy resource files.
        if (action == ProjectItemAction::CreateSound || action == ProjectItemAction::CreateMusic)
        {
            static_cast<void>(mDocuments->OpenDocument(mAudioDocument));
            Audio_->PromptCreateDefinition(action == ProjectItemAction::CreateMusic);
        }
        else if (action == ProjectItemAction::AddExisting)
        {
            showToolWindow(mContentDock);
            Content_->ChooseImport();
        }
        return;
    }
    if (action == ProjectItemAction::Create && kind == ProjectItemKind::RenderGraph)
    {
        static_cast<void>(mDocuments->OpenDocument(Renderer_));
        static_cast<void>(Renderer_->PromptNewGraph());
        // Graph creation is asynchronous; DocumentChanged refreshes the tree on publication.
        return;
    }
    if (action == ProjectItemAction::Create && kind == ProjectItemKind::Sequence)
    {
        static_cast<void>(mDocuments->OpenDocument(World_));
        World_->CreateProjectSequence();
        return;
    }
    if (action == ProjectItemAction::AddExisting)
    {
        QString filter;
        switch (kind)
        {
            case ProjectItemKind::World:
                filter = QStringLiteral("Worlds (*.world.json)");
                break;
            case ProjectItemKind::RenderGraph:
                filter = QStringLiteral("Render graphs (*.lurender.json)");
                break;
            case ProjectItemKind::Shader:
                filter = QStringLiteral("Shaders (*.slang *.lushader.json)");
                break;
            case ProjectItemKind::Scripts:
                filter = QStringLiteral("Scripts (*.luau *.lua)");
                break;
            case ProjectItemKind::Sequence:
                filter = QStringLiteral("Sequences (*.luseq.json)");
                break;
            default:
                return;
        }
        OpenEditorDocument(
            this,
            { .Title = QStringLiteral("Add existing project file"), .Directory = root, .Filter = filter },
            [this, root, epoch, kind](const QString& source) {
                if (root != ProjectLayoutRoot_ || epoch != Controller_->State().ProjectEpoch ||
                    Controller_->Caps().CanEdit == false || Content_->Busy() == true)
                {
                    return;
                }
                if (ProjectFiles::IsProjectFile(root, source) == true)
                {
                    mProjectExplorer->Refresh();
                    openProjectItem(kind, source);
                    return;
                }
                bool isAccepted = false;
                const QString relative =
                    QInputDialog::getText(this,
                                          QStringLiteral("Add existing file"),
                                          QStringLiteral("Destination relative to the project (existing folder). "
                                                         "Companion files must be added separately."),
                                          QLineEdit::Normal,
                                          QFileInfo(source).fileName(),
                                          &isAccepted)
                        .trimmed();
                if (isAccepted == false || root != ProjectLayoutRoot_ || epoch != Controller_->State().ProjectEpoch ||
                    Controller_->Caps().CanEdit == false || Content_->Busy() == true)
                {
                    return;
                }
                QString error;
                if (ProjectFiles::Add(root, source, relative, error) == false)
                {
                    QMessageBox::warning(this, QStringLiteral("Cannot add file"), error);
                    return;
                }
#if defined(Q_OS_WASM)
                MarkBrowserEdited();
#endif
                mProjectExplorer->Refresh();
                statusBar()->showMessage(QStringLiteral("Added %1.").arg(relative), FILE_MESSAGE_MILLISECONDS);
            });
        return;
    }
    if (action == ProjectItemAction::Create)
    {
        const QString suffix = GetDefaultSuffix(kind);
        if (suffix.isEmpty() == true)
        {
            return;
        }
        bool isAccepted = false;
        QString relative = QInputDialog::getText(this,
                                                 QStringLiteral("New project file"),
                                                 QStringLiteral("File path relative to the project (existing folder)"),
                                                 QLineEdit::Normal,
                                                 QStringLiteral("new") + suffix,
                                                 &isAccepted)
                               .trimmed();
        if (isAccepted == false || isCurrent() == false)
        {
            return;
        }
        if (relative.endsWith(suffix, Qt::CaseInsensitive) == false)
        {
            relative += suffix;
        }
        if (kind == ProjectItemKind::World)
        {
            if (World_->Create(QDir(root).filePath(relative)) == true)
            {
                static_cast<void>(mDocuments->OpenDocument(World_));
                // Keep the normal New World draft/save contract: no disk writes until Save.
            }
            return;
        }
        const QByteArray bytes =
            kind == ProjectItemKind::Shader
                ? QByteArray("// Project shader source. Add its entry points to a shader manifest before building.\n")
                : QByteArray("-- Project script source. Register it in the project's script package before cooking.\n");
        QString error;
        if (ProjectFiles::Create(root, relative, bytes, error) == false)
        {
            QMessageBox::warning(this, QStringLiteral("Cannot create file"), error);
            return;
        }
#if defined(Q_OS_WASM)
        MarkBrowserEdited();
#endif
        mProjectExplorer->Refresh();
        statusBar()->showMessage(
            QStringLiteral("Created %1. Register the source in its shader or script package before building.")
                .arg(relative),
            FILE_MESSAGE_MILLISECONDS);
        return;
    }
    if (ProjectFiles::IsProjectFile(root, path) == false)
    {
        mProjectExplorer->Refresh();
        statusBar()->showMessage(QStringLiteral("The selected file no longer exists in this project."),
                                 FILE_MESSAGE_MILLISECONDS);
        return;
    }
    if (action == ProjectItemAction::RenameOrMove)
    {
        // A package shader moves inside its render-graph draft, so programs and includes follow it; Save writes it.
        openProjectItem(ProjectItemKind::Shader, path);
        const RenderGraphDocument& document = Renderer_->GetDocument();
        const QString relative =
            document.IsLoaded() == true ? QDir(document.GetPackageRoot()).relativeFilePath(path) : QString();
        if (kind != ProjectItemKind::Shader || document.GetFiles().contains(relative) == false)
        {
            statusBar()->showMessage(
                QStringLiteral("Rename or Move works on shader files of a render-graph package. Open the package's "
                               "graph first, or move this file outside the editor and update what includes it."),
                FILE_MESSAGE_MILLISECONDS);
            return;
        }
        static_cast<void>(Renderer_->RequestMoveShaderSource(relative));
        return;
    }
    ProjectFileResult result;
    if (action == ProjectItemAction::Duplicate)
    {
        const bool shouldCopyPackage = kind == ProjectItemKind::RenderGraph && QFileInfo(path).absolutePath() != root;
        bool isAccepted = false;
        const QString initial = shouldCopyPackage == true
                                    ? QFileInfo(QFileInfo(path).absolutePath()).fileName() + QStringLiteral("_copy")
                                    : QStringLiteral("copy_") + QFileInfo(path).fileName();
        const QString name =
            QInputDialog::getText(
                this,
                QStringLiteral("Duplicate project item"),
                shouldCopyPackage == true
                    ? QStringLiteral("New sibling package folder (copies all companion files; saved contents only)")
                    : QStringLiteral("New file name (saved contents only; external references remain shared)"),
                QLineEdit::Normal,
                initial,
                &isAccepted)
                .trimmed();
        if (isAccepted == false || isCurrent() == false)
        {
            return;
        }
        if (ProjectFiles::Duplicate(root, path, name, shouldCopyPackage, result) == false)
        {
            QMessageBox::warning(this, QStringLiteral("Cannot duplicate item"), result.Error);
            return;
        }
    }
    else
    {
        return;
    }
#if defined(Q_OS_WASM)
    MarkBrowserEdited();
#endif
    mProjectExplorer->Refresh();
    statusBar()->showMessage(QStringLiteral("Created %1.").arg(QDir::toNativeSeparators(result.Path)),
                             FILE_MESSAGE_MILLISECONDS);
}

void MainWindow::removeProjectItems(ProjectItemKind kind, const QStringList& paths, bool shouldRemoveFolder)
{
    const QString root = ProjectLayoutRoot_;
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    const auto canRemove = [this, root, epoch]() {
        return root.isEmpty() == false && root == ProjectLayoutRoot_ && epoch == Controller_->State().ProjectEpoch &&
               Controller_->Caps().CanEdit == true && Content_->Busy() == false && AudioClosing_ == false;
    };
    if (canRemove() == false)
    {
        statusBar()->showMessage(QStringLiteral("Wait for the current project operation to finish, then try again."),
                                 FILE_MESSAGE_MILLISECONDS);
        return;
    }
    if (paths.isEmpty() == true || (paths.size() > 1 && kind != ProjectItemKind::RenderGraph))
    {
        return;
    }
    QString folder;
    if (shouldRemoveFolder == true)
    {
        if (kind != ProjectItemKind::RenderGraph || paths.size() != 1)
        {
            return;
        }
        folder = ProjectFiles::GetRenderGraphFolder(root, paths.first());
        if (folder.isEmpty() == true)
        {
            mProjectExplorer->Refresh();
            statusBar()->showMessage(QStringLiteral("Select an existing graph in a project subfolder."),
                                     FILE_MESSAGE_MILLISECONDS);
            return;
        }
    }
    const auto getLoadedGraphFiles = [this, &paths, &folder]() {
        return GetAffectedGraphFiles(Renderer_->GetDocument(), paths, folder);
    };
    const auto isOtherDocumentOpen = [this, kind, &paths, &getLoadedGraphFiles, &folder]() {
        if (folder.isEmpty() == false)
        {
            for (const CodeDocumentTab* tab : mCodeArea->GetTabs())
            {
                if (tab->GetHostOrNull() != nullptr &&
                    IsInFolder(folder, QFileInfo(tab->GetPath()).canonicalFilePath()) == true)
                {
                    return true;
                }
            }
            return IsInFolder(folder, QFileInfo(World_->Path()).canonicalFilePath()) == true ||
                   IsInFolder(folder, QFileInfo(Scripts_->GetPath()).canonicalFilePath()) == true;
        }
        const QString canonical = QFileInfo(paths.first()).canonicalFilePath();
        if (canonical.isEmpty() == true)
        {
            return false;
        }
        return (kind == ProjectItemKind::World && QFileInfo(World_->Path()).canonicalFilePath() == canonical) ||
               (kind == ProjectItemKind::Scripts && QFileInfo(Scripts_->GetPath()).canonicalFilePath() == canonical) ||
               (kind == ProjectItemKind::Shader && getLoadedGraphFiles().isEmpty() == false);
    };
    QStringList relativePaths;
    for (const QString& path : paths)
    {
        if (ProjectFiles::IsProjectFile(root, path) == false)
        {
            mProjectExplorer->Refresh();
            statusBar()->showMessage(QStringLiteral("The selected files changed. Select the files again."),
                                     FILE_MESSAGE_MILLISECONDS);
            return;
        }
        relativePaths.append(QDir(root).relativeFilePath(path));
    }
    // Supported removals never leave ludus.rendering.json naming a missing World, scene or graph root: stop before
    // moving anything and lead to the binding that needs repair.
    const QString bindingBlock =
        getGraphBindingRemovalBlock(folder.isEmpty() == true ? paths : QStringList{folder} + paths);
    if (bindingBlock.isEmpty() == false)
    {
        QMessageBox blocked(QMessageBox::Information,
                            QStringLiteral("Files are bound to render graphs"),
                            QStringLiteral("These files are still used by the project's render graph bindings."),
                            QMessageBox::Cancel,
                            this);
        blocked.setTextFormat(Qt::PlainText);
        blocked.setInformativeText(bindingBlock);
        const QPushButton* open = blocked.addButton(QStringLiteral("Open Graph Bindings"), QMessageBox::AcceptRole);
        blocked.setDefaultButton(QMessageBox::Cancel);
        blocked.exec();
        if (blocked.clickedButton() == open)
        {
            GraphBindingScope scope;
            const QString relative = QDir(mGraphBindingsOrNull->GetProjectRoot())
                                         .relativeFilePath(QFileInfo(paths.first()).canonicalFilePath());
            if (kind == ProjectItemKind::World)
            {
                scope = GraphBindingScope{ .Kind = GraphBindingTarget::World, .Path = relative };
            }
            showGraphBindings(scope);
        }
        return;
    }
    if (isOtherDocumentOpen() == true)
    {
        QMessageBox::information(
            this,
            QStringLiteral("Item is in use"),
            shouldRemoveFolder == true ? QStringLiteral("Close Code tabs in this folder and switch away from any World "
                                                        "or script loaded from it, then remove the folder.")
            : kind == ProjectItemKind::Shader
                ? QStringLiteral("Open a different render graph package, then remove this shader file.")
                : QStringLiteral("Load a different document of the same kind, then remove this file."));
        return;
    }
    const bool shouldSaveGraph = getLoadedGraphFiles().isEmpty() == false && Renderer_->CanSave() == true;
    QString explanation =
        QStringLiteral("Use Restore Removed Files in Project Explorer to bring them back. References keep "
                       "their original paths.");
    QString question = paths.size() == 1 ? QStringLiteral("Remove %1?").arg(relativePaths.first())
                                         : QStringLiteral("Remove %1 render graphs?").arg(paths.size());
    if (shouldRemoveFolder == true)
    {
        question = QStringLiteral("Remove the entire folder %1?").arg(QDir(root).relativeFilePath(folder));
        explanation.prepend(QStringLiteral(
            "This removes every graph, shader, subfolder and other file inside, including hidden files. "));
    }
    if (shouldSaveGraph == true)
    {
        explanation +=
            QStringLiteral("\n\nThe editor will save pending changes to the open graph package before removal.");
    }
    QMessageBox confirmation(QMessageBox::Question,
                             shouldRemoveFolder == true ? QStringLiteral("Remove Render Graph Folder")
                                                        : QStringLiteral("Remove project files"),
                             question,
                             QMessageBox::Cancel,
                             this);
    confirmation.setTextFormat(Qt::PlainText);
    confirmation.setInformativeText(explanation);
    if (paths.size() > 1)
    {
        confirmation.setDetailedText(relativePaths.join(QLatin1Char('\n')));
    }
    const QPushButton* remove =
        confirmation.addButton(shouldSaveGraph == true ? QStringLiteral("Save and Remove") : QStringLiteral("Remove"),
                               QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() != remove || canRemove() == false || isOtherDocumentOpen() == true)
    {
        return;
    }
    const QStringList loadedGraphFiles = getLoadedGraphFiles();
    if (loadedGraphFiles.isEmpty() == false && Renderer_->CanSave() == true)
    {
        const RenderGraphDocument& graph = Renderer_->GetDocument();
        const QStringList draft = graph.GetFiles();
        const QDir package(graph.GetPackageRoot());
        for (const QString& path : loadedGraphFiles)
        {
            const QString relative = package.relativeFilePath(path);
            if (draft.contains(relative) == false)
            {
                QMessageBox::warning(this,
                                     QStringLiteral("Cannot remove graph"),
                                     QStringLiteral("Saving the current draft would delete %1. Use graph edit history "
                                                    "to restore it to the draft, then remove it from Project Explorer.")
                                         .arg(relative));
                return;
            }
        }
        if (shouldSaveGraph == false || Renderer_->Save() == false)
        {
            QMessageBox::warning(
                this,
                QStringLiteral("Cannot remove render graphs"),
                QStringLiteral("Save the open graph package, then try removing the selected files again."));
            return;
        }
    }

    ProjectFileResult result;
    // The Rendering workspace watches its package folder, and Windows refuses to rename a watched directory.
    if (shouldRemoveFolder == true)
    {
        Renderer_->ReleaseSourceWatch();
    }
    const bool isRemoved = shouldRemoveFolder == true
                               ? ProjectFiles::RemoveRenderGraphFolder(root, paths.first(), result)
                               : ProjectFiles::Remove(root, paths, result);
    for (const QString& path : loadedGraphFiles)
    {
        if (QFileInfo::exists(path) == false)
        {
            Renderer_->ReloadAfterGraphRemoval();
            break;
        }
    }
    if (shouldRemoveFolder == true)
    {
        Renderer_->RestoreSourceWatch();
    }
    mProjectExplorer->Refresh();
    if (isRemoved == false)
    {
        QMessageBox::warning(this, QStringLiteral("Cannot remove project files"), result.Error);
        return;
    }
#if defined(Q_OS_WASM)
    MarkBrowserEdited();
#endif
    statusBar()->showMessage(
        QStringLiteral("Removed. Right-click in Project Explorer and choose Restore Removed Files to undo."),
        FILE_MESSAGE_MILLISECONDS);
}
} // namespace ludus::editor
