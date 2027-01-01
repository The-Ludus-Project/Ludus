// MainWindow routing between tool windows and documents: Project Explorer opens
// documents, the Error List navigates to diagnostics, Properties follows the
// active document, render-graph commands follow the Renderer document, and
// Tools > Options edits the Renderer document's build settings.
// The tool windows and the document well are separate components; this file
// only connects their requests to the document owners' existing operations.

#include "internal/activity_chip.h"
#include "internal/audio_workspace.h"
#include "internal/code_editor_area.h"
#include "internal/code_status_bar.h"
#include "internal/configuration_workspace.h"
#include "internal/content_browser.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/editor_commands.h"
#include "internal/error_list.h"
#include "internal/external_code_editor.h"
#include "internal/graph_bindings_document.h"
#include "internal/main_window.h"
#include "internal/options_dialog.h"
#include "internal/project_explorer.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_diagnostics.h"
#include "internal/render_graph_job.h"
#include "internal/renderer_workspace.h"
#include "internal/script_workspace.h"
#include "internal/startup_sound.h"
#include "internal/state_view.h"
#include "internal/theme_preferences.h"
#include "internal/workspace_style.h"
#include "internal/world_coverage.h"
#include "internal/world_data_document.h"
#include "internal/world_workspace.h"

#if !defined(Q_OS_WASM)
#    include "internal/render_callback_panel.h"
#endif

#include <ludus/foundation/base/types.h>

#include <QAction>
#include <QDir>
#include <QDockWidget>
#include <QFileInfo>
#include <QKeySequence>
#include <QLabel>
#include <QLatin1StringView>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStringList>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QToolBar>

namespace ludus::editor
{
namespace
{
enum PropertiesPage : foundation::uint8
{
    EMPTY_PROPERTIES_PAGE,
    WORLD_PROPERTIES_PAGE,
    RENDER_GRAPH_PROPERTIES_PAGE,
};
/// Pages of the Project Explorer dock, in the order main_window_layout.cpp adds them.
enum ProjectExplorerPage : foundation::uint8
{
    PROJECT_EXPLORER_PAGE,
    NO_PROJECT_EXPLORER_PAGE,
};
constexpr foundation::int32 STATUS_MESSAGE_MILLISECONDS = 8000;
constexpr QLatin1StringView RENDER_GRAPH_SUFFIX{".lurender.json"};
constexpr QLatin1StringView MAIN_RENDER_GRAPH{"main.lurender.json"};

/// Root render graph of the package that contains a shader file: the nearest folder,
/// from the shader's own up to root, holding a .lurender.json (main.lurender.json first).
// The shader file and the project root are distinct named paths.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
[[nodiscard]] QString FindPackageGraph(const QString& shader, const QString& root)
{
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    QDir folder = QFileInfo(shader).absoluteDir();
    while (canonicalRoot.isEmpty() == false &&
           (folder.canonicalPath() == canonicalRoot ||
            folder.canonicalPath().startsWith(canonicalRoot + QLatin1Char('/')) == true))
    {
        if (folder.exists(MAIN_RENDER_GRAPH) == true)
        {
            return folder.filePath(MAIN_RENDER_GRAPH);
        }
        const QStringList graphs =
            folder.entryList({QStringLiteral("*") + RENDER_GRAPH_SUFFIX}, QDir::Files | QDir::NoSymLinks, QDir::Name);
        if (graphs.isEmpty() == false)
        {
            return folder.filePath(graphs.first());
        }
        if (folder.cdUp() == false)
        {
            break;
        }
    }
    return {};
}
} // namespace

void MainWindow::openProjectItem(ProjectItemKind kind, const QString& path)
{
    switch (kind)
    {
        case ProjectItemKind::Folder:
            return;
        case ProjectItemKind::ProjectSettings:
            static_cast<void>(mDocuments->OpenDocument(ProjectSettings_));
            return;
        case ProjectItemKind::World:
            static_cast<void>(mDocuments->OpenDocument(World_));
            if (path != World_->Path())
            {
                static_cast<void>(World_->Open(path));
            }
            return;
        case ProjectItemKind::RenderGraph:
        case ProjectItemKind::Shader: {
            // Load the owning package before opening its shader draft in Code.
            const QString graph =
                kind == ProjectItemKind::RenderGraph ? path : FindPackageGraph(path, ProjectLayoutRoot_);
            const RenderGraphDocument& document = Renderer_->GetDocument();
            const QString current = document.IsLoaded() == true
                                        ? QDir(document.GetPackageRoot()).filePath(document.GetRootGraph())
                                        : QString();
            const bool isCurrent = graph.isEmpty() == false &&
                                   QFileInfo(graph).canonicalFilePath() == QFileInfo(current).canonicalFilePath();
            if (graph.isEmpty() == true)
            {
                // A shader with no owning render-graph package opens as an
                // ordinary code tab (CE01); Open Externally stays available.
                openCodeFile(path, true);
                return;
            }
            if (isCurrent == false && (Renderer_->ConfirmDiscard() == false || Renderer_->OpenGraph(graph) == false))
            {
                return;
            }
            if (kind == ProjectItemKind::Shader &&
                Renderer_->OpenGraphSource(QDir(Renderer_->GetDocument().GetPackageRoot()).relativeFilePath(path),
                                           true) == true)
            {
                return;
            }
            static_cast<void>(mDocuments->OpenDocument(Renderer_));
            return;
        }
        case ProjectItemKind::Scripts:
            if (path.isEmpty() == false)
            {
                // A script file opens as a code tab; the Scripts work area moves
                // onto CodeEditor in a later M1 change. Open Externally stays.
                openCodeFile(path, true);
            }
            else
            {
                static_cast<void>(mDocuments->OpenDocument(Scripts_));
            }
            return;
        case ProjectItemKind::Sequence:
            static_cast<void>(mDocuments->OpenDocument(World_));
            World_->OpenProjectSequence(path);
            return;
        case ProjectItemKind::Audio:
            static_cast<void>(mDocuments->OpenDocument(mAudioDocument));
            return;
        case ProjectItemKind::Content:
            showToolWindow(mContentDock);
            return;
        case ProjectItemKind::Configuration:
            static_cast<void>(mDocuments->OpenDocument(Configuration_));
            return;
    }
}

void MainWindow::openCodeFile(const QString& path, bool isPreview, foundation::int32 line, foundation::int32 column)
{
    if (path.isEmpty() == true)
    {
        return;
    }
    const RenderGraphDocument& graph = Renderer_->GetDocument();
    if (graph.IsLoaded() == true &&
        Renderer_->OpenGraphSource(QDir(graph.GetPackageRoot()).relativeFilePath(path), isPreview) == true)
    {
        return;
    }
#if !defined(Q_OS_WASM)
    // Edits to a generated callback file are lost, so a location in one opens its owner.
    if (line > 0 && mRenderCallbacksOrNull != nullptr &&
        mRenderCallbacksOrNull->OpenGeneratedReference(path, line) == true)
    {
        return;
    }
#endif
    // Opening the tab brings the Code document forward. A load failure is
    // reported by the area's OpenFailed handler, which leaves Open Externally
    // available on native hosts (the Project Explorer context menu and the
    // render-graph Source menu keep their existing Open Externally actions).
    bool isOpened = false;
    if (line > 0)
    {
        isOpened = mCodeArea->OpenFileAtLocation(path, line, column);
    }
    else
    {
        isOpened = isPreview == true ? mCodeArea->OpenFileFromProjectExplorer(path) : mCodeArea->OpenFile(path, false);
    }
    if (isOpened == true)
    {
        static_cast<void>(mDocuments->OpenDocument(mCodeArea));
    }
}

bool MainWindow::offerLuminaireRepair()
{
    const RenderGraphLuminaireCoverage repair = Renderer_->MakeRenderWarningRepair();
    if (repair.Repair == RenderGraphLuminaireRepair::None)
    {
        return false;
    }
    const bool isAdd = repair.Repair == RenderGraphLuminaireRepair::AddLuminaire;
    QMessageBox confirmation(QMessageBox::Question,
                             isAdd == true ? QStringLiteral("Add luminaire?") : QStringLiteral("Fit luminaire?"),
                             QString{},
                             QMessageBox::Cancel,
                             this);
    confirmation.setObjectName(QStringLiteral("renderGraphLuminaireRepairConfirmation"));
    const QString placement =
        QStringLiteral("a %1 m panel facing down at (%2, %3, %4)")
            .arg(static_cast<foundation::float64>(2 * repair.Placement.HalfExtentWorld), 0, 'f', 2)
            .arg(static_cast<foundation::float64>(repair.Placement.PositionWorld.X), 0, 'f', 2)
            .arg(static_cast<foundation::float64>(repair.Placement.PositionWorld.Y), 0, 'f', 2)
            .arg(static_cast<foundation::float64>(repair.Placement.PositionWorld.Z), 0, 'f', 2);
    confirmation.setText(
        (isAdd == true ? QStringLiteral("The slice-sampling-luminaire template lights surfaces only with the World's "
                                        "luminaires, and this World has none. Add %1, above the view of the "
                                        "viewport camera?")
                       : QStringLiteral("The World's luminaire cannot light it. Move and resize it to %1, above "
                                        "the view of the viewport camera?"))
            .arg(placement) +
        QStringLiteral("\n\nThe edit can be undone. Save the World to keep it."));
    QPushButton* accept =
        confirmation.addButton(isAdd == true ? QStringLiteral("Add luminaire") : QStringLiteral("Fit luminaire"),
                               QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() == accept)
    {
        static_cast<void>(mDocuments->OpenDocument(World_));
        static_cast<void>(World_->ApplyLuminaireRepair(repair));
    }
    return true;
}
bool MainWindow::offerSunRepair()
{
    const WorldLightingCoverage repair = Renderer_->MakeWorldLightingRepair();
    if (repair.Repair != WorldLightingRepair::AddSun)
    {
        return false;
    }
    // Significant digits of the offered illuminance.
    constexpr foundation::int32 ILLUMINANCE_DIGITS = 3;
    QMessageBox confirmation(QMessageBox::Question, QStringLiteral("Add sun?"), QString{}, QMessageBox::Cancel, this);
    confirmation.setObjectName(QStringLiteral("worldSunRepairConfirmation"));
    confirmation.setText(
        repair.Warning +
        QStringLiteral("\n\nAdd a directional light of %1 lux shining from %2 degrees above the horizon? Set its "
                       "intensity and turn it in the inspector.\n\nThe edit can be undone. Save the World to keep it.")
            .arg(static_cast<foundation::float64>(repair.Sun.IlluminanceLux), 0, 'g', ILLUMINANCE_DIGITS)
            .arg(static_cast<foundation::float64>(-repair.Sun.RotationDegrees.X), 0, 'f', 0));
    QPushButton* accept = confirmation.addButton(QStringLiteral("Add sun"), QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() == accept)
    {
        static_cast<void>(mDocuments->OpenDocument(World_));
        static_cast<void>(World_->ApplySunRepair(repair));
    }
    return true;
}
bool MainWindow::offerUniformRepair()
{
    const RenderGraphUniformRepair repair = Renderer_->MakeUniformRepair();
    if (repair.IsAvailable() == false)
    {
        return false;
    }
    const RenderGraphUniformCompletion plan = PlanWorldUniformRepair(World_->Document(), repair);
    // Objects named before the rest are counted, so a large World keeps a readable confirmation.
    constexpr qsizetype NAMED_OBJECTS = 5;
    QString objects = repair.EntityNames.mid(0, NAMED_OBJECTS).join(QStringLiteral(", "));
    if (repair.EntityNames.size() > NAMED_OBJECTS)
    {
        objects += QStringLiteral(" and %1 more").arg(repair.EntityNames.size() - NAMED_OBJECTS);
    }
    QMessageBox confirmation(QMessageBox::Question,
                             QStringLiteral("Add per-draw values?"),
                             QString{},
                             QMessageBox::Cancel,
                             this);
    confirmation.setObjectName(QStringLiteral("worldUniformRepairConfirmation"));
    QString text = QStringLiteral("The renderer reads %1 for every object it draws, and %2 %3 no value for it.\n\n"
                                  "Add the missing values, set to 0, to each renderable's coverage?")
                       .arg(repair.FieldNames.join(QStringLiteral(", ")),
                            objects,
                            repair.EntityNames.size() == 1 ? QStringLiteral("has") : QStringLiteral("have"));
    if (plan.Replaced != 0)
    {
        text += QStringLiteral(" This replaces %1 authored values that have the wrong number of components.")
                    .arg(plan.Replaced);
    }
    confirmation.setText(text + QStringLiteral("\n\nThe edit can be undone. Save the World to keep it."));
    QPushButton* accept = confirmation.addButton(QStringLiteral("Add values"), QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() == accept)
    {
        static_cast<void>(mDocuments->OpenDocument(World_));
        if (World_->ApplyUniformRepair(repair) == true)
        {
            static_cast<void>(Renderer_->RestageAfterUniformRepair(repair));
        }
    }
    return true;
}
void MainWindow::activateErrorEntry(const ErrorListEntry& entry)
{
    if (entry.Producer == ErrorListProducer::WorldOpen)
    {
        static_cast<void>(mDocuments->OpenDocument(World_));
        World_->FocusOpenProblem();
        return;
    }
    if (entry.Producer == ErrorListProducer::RenderPreview)
    {
        // A missing World feature is repaired in the graph's code: land on the table naming the function to call.
        if (entry.Code == QLatin1String(graphics::renderer::WORLD_FEATURE_WARNING_CODE))
        {
            static_cast<void>(mDocuments->OpenDocument(Renderer_));
            showToolWindow(mRenderPreviewDock);
            Renderer_->RevealWorldFeatures();
            return;
        }
        if (entry.Severity == ErrorListSeverity::Error && offerUniformRepair() == true)
        {
            return;
        }
        if (entry.Severity == ErrorListSeverity::Warning &&
            (offerLuminaireRepair() == true || offerSunRepair() == true))
        {
            return;
        }
        static_cast<void>(mDocuments->OpenDocument(Renderer_));
        showToolWindow(mRenderPreviewDock);
        return;
    }
#if !defined(Q_OS_WASM)
    if (entry.Producer == ErrorListProducer::RenderCallback)
    {
        mRenderCallbacksOrNull->ActivateEntry(entry.SourceIndex);
        return;
    }
#endif
    if (entry.Producer == ErrorListProducer::ScriptCook)
    {
        static_cast<void>(mDocuments->OpenDocument(Scripts_));
        if (Scripts_->ActivateCookDiagnostic(entry.SourceIndex) == false)
        {
            statusBar()->showMessage(QStringLiteral("Save the source and cook again to refresh this location."),
                                     STATUS_MESSAGE_MILLISECONDS);
        }
        return;
    }
    if (entry.Producer == ErrorListProducer::Analysis)
    {
        static_cast<void>(mDocuments->OpenDocument(Renderer_));
        if (Renderer_->ActivateAnalysisDiagnostic(entry.File, entry.SourceIndex) == false)
        {
            statusBar()->showMessage(QStringLiteral("This analysis message was replaced. Choose its newer row."),
                                     STATUS_MESSAGE_MILLISECONDS);
        }
        return;
    }
    if (entry.Producer == ErrorListProducer::RenderGraph)
    {
        // RendererWorkspace owns the authored-location mapping (graph node, source line or
        // the manifest record of a generated wrapper); its rows match the Error List's.
        if (entry.SourceProvenance.SelectedSite >= 0)
        {
            if (Renderer_->ActivateDiagnosticSite(entry.SourceProvenance.Request,
                                                  entry.SourceIndex,
                                                  entry.SourceProvenance.SelectedSite) == false)
            {
                statusBar()->showMessage(QStringLiteral("The source location is no longer current. Validate again."),
                                         STATUS_MESSAGE_MILLISECONDS);
            }
            return;
        }
        if (Renderer_->ActivateDiagnostic(entry.SourceIndex) == false)
        {
            statusBar()->showMessage(QStringLiteral("This diagnostic has no authored location in the open graph."),
                                     STATUS_MESSAGE_MILLISECONDS);
        }
        return;
    }
    // Build diagnostics refer to arbitrary project files; select the line in Output.
    showToolWindow(OutputDock_);
    const QTextBlock block = Output_->document()->findBlockByNumber(entry.SourceIndex);
    if (block.isValid() == true)
    {
        QTextCursor cursor(block);
        cursor.select(QTextCursor::LineUnderCursor);
        Output_->setTextCursor(cursor);
        Output_->centerCursor();
    }
}

void MainWindow::renderActiveDocument()
{
    QWidget* activeOrNull = mDocuments->GetActiveDocumentOrNull();
    if (mCodeStatusBarOrNull != nullptr)
    {
        mCodeStatusBarOrNull->SetActiveTab(activeOrNull == mCodeArea ? mCodeArea->GetActiveTabOrNull() : nullptr);
    }
    if (activeOrNull == World_)
    {
        mProperties->setCurrentIndex(WORLD_PROPERTIES_PAGE);
    }
    else if (activeOrNull == Renderer_)
    {
        // The Renderer document keeps its inspector current with its own selection.
        mProperties->setCurrentIndex(RENDER_GRAPH_PROPERTIES_PAGE);
        collapseResolvedGraphErrors();
    }
    else
    {
        renderEmptyStates();
        mProperties->setCurrentIndex(EMPTY_PROPERTIES_PAGE);
    }
    RenderDocumentActions();
    updateContextStrip();
}

void MainWindow::renderEmptyStates()
{
    const bool isProjectLoaded = Controller_->State().Document == DocumentState::ProjectLoaded;
    if (mProjectExplorerPagesOrNull != nullptr)
    {
        mProjectExplorerPagesOrNull->setCurrentIndex(isProjectLoaded == true ? PROJECT_EXPLORER_PAGE
                                                                             : NO_PROJECT_EXPLORER_PAGE);
    }
    StateViewContent content;
    if (isProjectLoaded == true)
    {
        content.Icon = EditorIcon::Information;
        content.Message = QStringLiteral("Nothing selected");
        content.Cause = QStringLiteral("Select a World entity or a render-graph node to edit it here.");
    }
    else
    {
        content.Icon = EditorIcon::Configuration;
        content.Message = QStringLiteral("No project is open");
        content.Cause =
            QStringLiteral("The selected entity or render-graph node is edited here once a project is open.");
    }
    mNoProperties->SetContent(content);
}

void MainWindow::renderActivity()
{
    if (mActivityBarOrNull == nullptr)
    {
        return;
    }
    mActivityBarOrNull->SetActivity(
        GetActivityLabel(Controller_->State().OperationPhase, Content_->Importing(), Renderer_->IsJobActive()),
        -1.0);
    const bool hasProblemReport =
        Renderer_->GetCanvas().GetDiagnostics().GetFreshness() != RenderGraphDiagnosticFreshness::None;
    mActivityBarOrNull->SetCounts(mErrorList->GetCount(ErrorListSeverity::Error),
                                  mErrorList->GetCount(ErrorListSeverity::Warning),
                                  hasProblemReport);
}

bool MainWindow::isRenderingWorkspaceVisible() const
{
    const bool isComposed =
        mDocuments->IsDocumentCurrent(Renderer_) == true && mDocuments->IsDocumentCurrent(World_) == true &&
        mDocuments->IsDocumentCurrent(mCodeArea) == true && Renderer_->IsGraphCodeActive() == true &&
        mDocuments->GetGroupIndex(Renderer_) != mDocuments->GetGroupIndex(World_);
    return isComposed == true || (mRenderingSession.GetChoice().isEmpty() == false &&
                                  isRenderingChoiceShown(mRenderingSession.GetChoice()) == true);
}

void MainWindow::updateContextStrip()
{
    const bool isCodeCurrent =
        mDocuments->IsDocumentCurrent(mCodeArea) == true && Renderer_->IsGraphCodeActive() == true;
    const bool isPaired = isCodeCurrent == true && mDocuments->IsDocumentCurrent(World_) == true &&
                          mDocuments->GetGroupIndex(mCodeArea) != mDocuments->GetGroupIndex(World_) &&
                          mDocuments->GetSplitOrientation() == Qt::Horizontal;
    Renderer_->SetRenderingWorkspaceVisible(isRenderingWorkspaceVisible());
    World_->SetChromeVisible(mIsViewportFocused == false && isPaired == false);
    // Keep cancellation reachable even after the author switches away from the graph.
    const bool shouldShow =
        mIsViewportFocused == false && (mPinGraphToolbarAction->isChecked() == true || isCodeCurrent == true ||
                                        mDocuments->IsDocumentCurrent(Renderer_) == true ||
                                        Renderer_->IsJobActive() == true || Renderer_->IsBuildPending() == true);
    if (mRenderGraphToolbar->isHidden() == shouldShow)
    {
        mRenderGraphToolbar->setVisible(shouldShow);
    }
}

void MainWindow::renderDocumentTitles()
{
    // The unsaved dot is independent of the title so tabs do not shift as edits come and go.
    const auto title = [](const QString& name, const QString& path) {
        const QString file = QFileInfo(path).fileName();
        return file.isEmpty() == true ? name : file;
    };
    const auto render = [this](QWidget* document, const QString& documentTitle, bool isModified) {
        mDocuments->SetDocumentTitle(document, documentTitle);
        mDocuments->SetDocumentModified(document, isModified);
    };
    const RenderGraphDocument& graph = Renderer_->GetDocument();
    render(World_, title(QStringLiteral("World"), World_->Path()), World_->Dirty());
    const QString graphPath = Renderer_->GetProjectRootGraphPath();
    const QString graphTitle = graphPath.isEmpty() == false
                                   ? GetProjectGraphLabel(graphPath)
                                   : title(QStringLiteral("Render Graph"), graph.GetRootGraph());
    mDocuments->SetDocumentTitle(Renderer_, graphTitle, graphPath);
    mDocuments->SetDocumentModified(Renderer_, Renderer_->IsDirty());
    render(Scripts_, QStringLiteral("Scripts"), Scripts_->Dirty());
    render(ProjectSettings_,
           QStringLiteral("Project Settings"),
           Controller_->State().Dirty() == true || Renderer_->IsDirty() == true ||
               (mGraphBindingsOrNull != nullptr && mGraphBindingsOrNull->IsDirty() == true) ||
               (mWorldDataOrNull != nullptr && mWorldDataOrNull->IsDirty() == true));
    render(Configuration_, QStringLiteral("Configuration"), Configuration_->Dirty());
}

void MainWindow::renderGraphCommands()
{
    mCodeViewportAction->setEnabled(Renderer_->GetDocument().IsLoaded() == true &&
                                    mDocuments->IsDocumentAvailable(mCodeArea) == true &&
                                    mDocuments->IsDocumentAvailable(World_) == true);
    mRenderingWorkspaceAction->setEnabled(mCodeViewportAction->isEnabled() == true &&
                                          mDocuments->IsDocumentAvailable(Renderer_) == true);
    mRemoveUnusedShadersAction->setEnabled(Renderer_->CanRemoveUnusedShaders());
    const bool canBuild = Renderer_->CanBuild();
    for (QAction* action : {mValidateGraphAction, mBuildGraphAction, mBuildPreviewGraphAction, mCookGraphAction})
    {
        action->setEnabled(canBuild);
    }
    mNewGraphAction->setEnabled(Renderer_->CanCreateGraph());
    mOpenGraphAction->setEnabled(Renderer_->CanCreateGraph());
    mCancelGraphAction->setEnabled(Renderer_->IsJobActive() == true || Renderer_->IsBuildPending() == true);
    mLivePreviewGraphAction->setEnabled(Renderer_->GetDocument().IsLoaded());
    renderDocumentTitles();
}

void MainWindow::showOptions()
{
    OptionsDialog* dialog = new OptionsDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->SetAppearance(GetSavedThemePreferences());
    dialog->SetKeymapProfile(mKeymap.GetActiveProfile());
    dialog->SetBuildSettings(Renderer_->GetBuildSettings());
    dialog->SetResolvedBuildTools(Renderer_->GetResolvedSdk(), Renderer_->GetResolvedBuildTools());
    dialog->SetPlaysStartupSound(ReadStartupSoundSetting(QSettings()));
    // Tool overrides belong to the project they were chosen for; a project change while the
    // dialog is open discards them.
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    connect(dialog, &QDialog::accepted, this, [this, dialog, epoch]() {
        const ThemePreferences before = GetSavedThemePreferences();
        const ThemePreferences after = dialog->GetAppearance();
        if (after.IsHighContrast != before.IsHighContrast || after.IsReducedMotion != before.IsReducedMotion)
        {
            SaveThemePreferences(after);
            UpdateWorkspaceStyle(this);
        }
        if (dialog->GetKeymapProfile() != mKeymap.GetActiveProfile())
        {
            mKeymap.SetActiveProfile(dialog->GetKeymapProfile());
            applyKeymap();
        }
#if !defined(Q_OS_WASM)
        // The startup sound is an editor-wide preference, kept whatever project is open.
        QSettings settings;
        WriteStartupSoundSetting(settings, dialog->ShouldPlayStartupSound());
#endif
        if (Controller_->State().ProjectEpoch == epoch)
        {
            Renderer_->SetBuildSettings(dialog->GetBuildSettings());
        }
    });
    dialog->open();
}

void MainWindow::renderGraphErrors()
{
    const RenderGraphJobResult& result = Renderer_->GetLastResult();
    if (result.IsSuccessful == false && result.Code == QStringLiteral("MissingTools"))
    {
        Controller_->ReportProjectSetupProblem(result.Message);
    }
    // ErrorList::ProblemsReported brings the list forward for new errors and warnings.
    const QString problem = Renderer_->GetRenderProblem();
    const RenderGraphDocument& document = Renderer_->GetDocument();
    const QString file =
        document.IsLoaded() == true ? QDir(document.GetPackageRoot()).filePath(document.GetRootGraph()) : QString{};
    mErrorList->ReplaceEntries(ErrorListProducer::RenderPreview,
                               MakeRenderPreviewErrorEntries(Renderer_->GetActivationProblem().isEmpty() == true
                                                                 ? Renderer_->GetUniformValuesProblem()
                                                                 : Renderer_->GetActivationProblem(),
                                                             file) +
                                   MakeRenderPreviewWarningEntries(Renderer_->GetRenderWarning(), file) +
                                   MakeRenderGraphFeatureWarningEntries(Renderer_->GetOmittedFeatureWarning(), file));
    // A successful compile does not establish that the viewport accepted its generation.
    mErrorList->ReplaceEntries(ErrorListProducer::RenderGraph,
                               Renderer_->GetDiagnosticCount() == 0 ||
                                       (result.IsSuccessful == true && problem.isEmpty() == false)
                                   ? QList<ErrorListEntry>{}
                                   : MakeRenderGraphErrorEntries(result));
    renderGraphCommands();
    collapseResolvedGraphErrors();
}

void MainWindow::collapseResolvedGraphErrors()
{
    if (mDocuments->GetActiveDocumentOrNull() != Renderer_ || mErrorList->GetCount(ErrorListSeverity::Error) != 0 ||
        mErrorList->GetCount(ErrorListSeverity::Warning) != 0 || mErrorListDock->visibleRegion().isEmpty() == true)
    {
        return;
    }
    // Only collapse the bottom tab group when Error List is the visible tab. An explicitly
    // selected Output, Search, Timing or Profiling view remains open; new problems reveal Error List.
    for (QDockWidget* dock : {mErrorListDock,
                              mSearchDockOrNull,
                              mReferencesDockOrNull,
                              mShaderUsagesDockOrNull,
                              mShaderTargetDockOrNull,
                              mShaderExplorerDockOrNull,
                              mProviderLibraryDockOrNull,
                              OutputDock_,
                              TimingDock_,
                              mProfilingDock})
    {
        if (dock != nullptr)
        {
            dock->hide();
        }
    }
}

void MainWindow::revealErrorList()
{
    if (mIsViewportFocused == true)
    {
        // Focus Viewport stays in place; the status bar says where to look.
        statusBar()->showMessage(QStringLiteral("New errors or warnings are in the Error List (%1).")
                                     .arg(QKeySequence(QString::fromUtf8(VIEW_ERROR_LIST_COMMAND.Shortcut))
                                              .toString(QKeySequence::NativeText)),
                                 STATUS_MESSAGE_MILLISECONDS);
        return;
    }
    // Like Visual Studio after a failed build: bring the Error List forward without taking focus.
    openToolWindow(mErrorListDock);
}

void MainWindow::renderBuildErrors()
{
    const QString output = Output_->toPlainText();
    if (output == mParsedBuildOutput)
    {
        return;
    }
    mParsedBuildOutput = output;
    mErrorList->ReplaceEntries(ErrorListProducer::Build, ParseBuildErrorEntries(output));
}
} // namespace ludus::editor
