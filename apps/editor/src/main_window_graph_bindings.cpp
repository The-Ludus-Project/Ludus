// World and scene graph binding routes of the main window (WB2): the World's Render Graphs menu, the canvas's
// Bind to World or Scene… and the checks that keep ludus.rendering.json from naming removed files.
// The draft and its history belong to GraphBindingsDocument; Project Settings shows and saves it.
#include "internal/document_well.h"
#include "internal/graph_binding_dialog.h"
#include "internal/graph_bindings_document.h"
#include "internal/graph_bindings_settings.h"
#include "internal/main_window.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"

#include <QDir>
#include <QFileInfo>
#include <QScrollArea>
#include <QStatusBar>

namespace ludus::editor
{
namespace
{
/// The project-relative spelling of an absolute path inside root; empty outside it.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): project root, then the path inside it
[[nodiscard]] QString GetProjectRelativePath(const QString& root, const QString& path)
{
    const QFileInfo info(path);
    const QString canonical = info.exists() == true ? info.canonicalFilePath() : info.absoluteFilePath();
    QString relative = root.isEmpty() == true ? QString() : QDir(root).relativeFilePath(canonical);
    if (relative.isEmpty() == true || relative.startsWith(QStringLiteral("../")) == true ||
        QDir::isAbsolutePath(relative) == true)
    {
        return {};
    }
    return relative;
}
} // namespace

void MainWindow::showGraphBindings(const GraphBindingScope& scope)
{
    static_cast<void>(mDocuments->OpenDocument(ProjectSettings_));
    if (mGraphBindingsSettingsOrNull->SelectScope(scope) == false)
    {
        static_cast<void>(mGraphBindingsSettingsOrNull->SelectScope(GraphBindingScope{}));
    }
    QScrollArea* scrollOrNull = qobject_cast<QScrollArea*>(ProjectSettings_);
    if (scrollOrNull != nullptr)
    {
        scrollOrNull->ensureWidgetVisible(mGraphBindingsSettingsOrNull);
    }
    mGraphBindingsSettingsOrNull->FocusChoices();
    RenderDocumentActions();
}

void MainWindow::editWorldGraphBindings(WorldGraphBindingCommand command)
{
    const QString root = mGraphBindingsOrNull->GetProjectRoot();
    const QString relative = World_->Path().isEmpty() == true || QFileInfo::exists(World_->Path()) == false
                                 ? QString()
                                 : GetProjectRelativePath(root, World_->Path());
    // A rejected request is reported where it started: the World's status line.
    if (relative.isEmpty() == true)
    {
        statusBar()->showMessage(QStringLiteral("Save this World inside the project first; render graph choices "
                                                "belong to a saved World file."));
        return;
    }
    const GraphBindingScope scope{ .Kind = GraphBindingTarget::World, .Path = relative };
    if (command == WorldGraphBindingCommand::Show)
    {
        showGraphBindings(scope);
        return;
    }
    if (mGraphBindingsOrNull->CanEdit() == false)
    {
        statusBar()->showMessage(mGraphBindingsOrNull->GetUnavailableReason().isEmpty() == false
                                     ? mGraphBindingsOrNull->GetUnavailableReason()
                                     : QStringLiteral("Graph bindings are loading or saving. Try again in a moment."));
        return;
    }
    // Without a file, customizing also sets bindings up from today's discovery, in the same edit.
    GraphBindings draft = mGraphBindingsOrNull->GetEditableDraft();
    QString error;
    const bool isCustomize = command == WorldGraphBindingCommand::Customize;
    const bool isChanged = isCustomize == true ? CustomizeGraphBindingTarget(draft, scope, error)
                                               : UseSharedGraphChoices(draft, scope, error);
    if (isChanged == false ||
        mGraphBindingsOrNull->Edit(draft,
                                   isCustomize == true ? "Customize World Bindings" : "Use Shared Choices",
                                   error) == false)
    {
        statusBar()->showMessage(error);
        return;
    }
    showGraphBindings(scope);
    statusBar()->showMessage(isCustomize == true
                                 ? QStringLiteral("%1 has its own render graph choices. Add graphs and Make Default in "
                                                  "Project Settings, then save.")
                                       .arg(relative)
                                 : QStringLiteral("%1 inherits the shared render graph choices. Save Project Settings "
                                                  "to keep this.")
                                       .arg(relative));
}

void MainWindow::bindRenderGraph(const QString& rootPath, const QString& configuration)
{
    if (mGraphBindingsOrNull->IsLoaded() == false || mGraphBindingsOrNull->GetUnavailableReason().isEmpty() == false)
    {
        Renderer_->ShowStatus(mGraphBindingsOrNull->GetUnavailableReason().isEmpty() == false
                                  ? mGraphBindingsOrNull->GetUnavailableReason()
                                  : QStringLiteral("Graph bindings are still loading. Choose Bind to World or Scene "
                                                   "again in a moment."));
        return;
    }
    GraphBindingDialog* dialog = new GraphBindingDialog(*mGraphBindingsOrNull, rootPath, configuration, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::accepted, this, [this, dialog]() {
        Renderer_->ShowStatus(QStringLiteral("Bound %1 in the Project Settings draft. Review or undo it in Project "
                                             "Settings → Render graph bindings, then save Project Settings.")
                                  .arg(dialog->GetKey()));
    });
    dialog->open();
}

QString MainWindow::getGraphBindingRemovalBlock(const QStringList& paths) const
{
    const QString root = mGraphBindingsOrNull->GetProjectRoot();
    QStringList bound;
    for (const QString& path : paths)
    {
        const QString relative = GetProjectRelativePath(root, path);
        if (relative.isEmpty() == true)
        {
            continue;
        }
        for (const GraphBindings* bindings : {&mGraphBindingsOrNull->GetSaved(), &mGraphBindingsOrNull->GetDraft()})
        {
            for (const GraphBindingRow& row : bindings->Targets)
            {
                const QString line = DescribeGraphBindingScope(row.Target) + QStringLiteral(" has its own choices");
                if ((row.Target.Path == relative || row.Target.Path.startsWith(relative + QLatin1Char('/')) == true) &&
                    bound.contains(line) == false)
                {
                    bound.append(line);
                }
            }
            for (const QString& key : FindGraphRootsAt(*bindings, relative))
            {
                const QString line = QStringLiteral("Graph %1 (%2) is declared").arg(key, bindings->GetRootPath(key));
                if (bound.contains(line) == false)
                {
                    bound.append(line);
                }
            }
        }
    }
    if (bound.isEmpty() == true)
    {
        return {};
    }
    return QStringLiteral("%1 still refers to these files:\n%2\n\nIn Project Settings → Render graph bindings, choose "
                          "Use Shared Choices for each World or scene and Remove Graph (or Rebind Graph) for each "
                          "graph, save, then remove the files. Nothing was moved.")
        .arg(GetGraphBindingsFileName(), bound.join(QLatin1Char('\n')));
}
} // namespace ludus::editor
