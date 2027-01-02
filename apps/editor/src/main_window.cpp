#include "internal/main_window.h"
#include "internal/native_debug_workspace.h"

#include <ludus/foundation/base/config.h>
#if defined(LUDUS_EDITOR_CRASH_CAPTURE)
#    include "internal/crash_reporting.h"
#endif
#include "internal/application_icon.h"
#include "internal/audio_workspace.h"
#include "internal/code_conflict_banner.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/command_palette.h"
#include "internal/configuration_workspace.h"
#include "internal/content_browser.h"
#include "internal/document_well.h"
#include "internal/edit_history.h"
#include "internal/editor_commands.h"
#include "internal/editor_files.h"
#include "internal/editor_guides.h"
#include "internal/editor_icons.h"
#include "internal/engine_pin.h"
#include "internal/error_list.h"
#include "internal/graph_bindings_document.h"
#include "internal/graph_bindings_settings.h"
#if LUDUS_TARGET_OS != LUDUS_OS_WEB
#    include "internal/animation_workflow.h"
#    include "internal/biome_workflow.h"
#    include "internal/environment_graph.h"
#    include "internal/environment_pack_workflow.h"
#    include "internal/localization_workflow.h"
#    include "internal/problem_report_dialog.h"
#    include "internal/ui_workflow.h"
#endif
#include "internal/path_text.h"
#include "internal/play_on_device.h"
#include "internal/play_on_device_dialog.h"
#include "internal/play_progress.h"
#include "internal/play_start.h"
#include "internal/profiling_panel.h"
#include "internal/project_creation_dialog.h"
#include "internal/project_explorer.h"
#include "internal/project_rendering_settings.h"
#include "internal/project_save_conflict_dialog.h"
#include "internal/project_setup_dialog.h"
#include "internal/recent_project_delegate.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/saved_graph_comparison_view.h"
#endif
#include "internal/notice_banner.h"
#include "internal/script_workspace.h"
#include "internal/search_tool_window.h"
#include "internal/settings_page.h"
#include "internal/setup_guidance.h"
#include "internal/shader_formatting.h"
#include "internal/state_view.h"
#include "internal/status_readiness.h"
#include "internal/target_platforms.h"
#include "internal/theme_colour.h"
#include "internal/timing_panel.h"
#include "internal/workspace_style.h"
#include "internal/world_data_document.h"
#include "internal/world_document_data.h"
#include "internal/world_document_screens.h"
#include "internal/world_json_references.h"
#include "internal/world_workspace.h"
#include <ludus/foundation/profiling/profiling.hpp>

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSettings>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTableWidget>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QWidget>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/version.hpp>

#include <cstring>
#include <optional>

namespace ludus::editor
{
namespace
{
// Build output streams in many small chunks; parse it for the Error List once it pauses.
constexpr foundation::int32 BUILD_ERRORS_DELAY_MILLISECONDS = 250;
/// How long a game playing in the viewport gets to close its window before Stop ends its process.
constexpr foundation::int32 PLAY_CLOSE_GRACE_MILLISECONDS = 3000;
/// How long the status bar confirms a Tab Moves Focus change.
constexpr foundation::int32 TAB_FOCUS_MESSAGE_MILLISECONDS = 4000;
constexpr foundation::int32 RELEASE_SAVE_POLL_MILLISECONDS = 100;
constexpr QLatin1StringView WORLD_RELEASE_PROFILE{"macos-world-release"};
} // namespace

MainWindow::MainWindow(EditorController* controller, QWidget* parent, const QString& workspaceSettingsFile)
    : QMainWindow(parent), Controller_(controller), WorkspaceSettingsFile_(workspaceSettingsFile),
      TimingDock_(new QDockWidget(QStringLiteral("Timing"), this)), Timing_(new TimingPanel(controller, TimingDock_)),
      mDocuments(new DocumentWell(this)), mAudioDocument(new QScrollArea(this)),
      mProjectExplorerDock(new QDockWidget(QStringLiteral("Project Explorer"), this)),
      mProjectExplorer(new ProjectExplorer(mProjectExplorerDock)),
      mPropertiesDock(new QDockWidget(QStringLiteral("Properties"), this)),
      mWorldListsDock(new QDockWidget(QStringLiteral("World Lists"), this)),
      mProperties(new QStackedWidget(mPropertiesDock)), mNoProperties(new StateView(mProperties)),
      mErrorListDock(new QDockWidget(QStringLiteral("Error List"), this)), mErrorList(new ErrorList(mErrorListDock)),
      mContentDock(new QDockWidget(QStringLiteral("Content"), this)),
      mRenderPreviewDock(new QDockWidget(QStringLiteral("Render Preview"), this)),
      mProfilingDock(new QDockWidget(QStringLiteral("Profiling"), this)),
      mRecordProfileAction(CreateEditorCommand(PROFILING_RECORD_COMMAND, this)),
      mCaptureFrameAction(CreateEditorCommand(PROFILING_CAPTURE_FRAME_COMMAND, this)),
      mStandardToolbar(new QToolBar(QStringLiteral("Standard"), this)),
      mRenderGraphToolbar(new QToolBar(QStringLiteral("Render Graph"), this)),
      mPinGraphToolbarAction(new QAction(QStringLiteral("Always Show Render Graph"), this)),
      mSessionToolbar(new QToolBar(QStringLiteral("Live Play Session"), this)),
      mNewGraphAction(CreateEditorCommand(RENDER_GRAPH_NEW_COMMAND, this)),
      mOpenGraphAction(CreateEditorCommand(RENDER_GRAPH_OPEN_COMMAND, this)),
      mRemoveUnusedShadersAction(CreateEditorCommand(RENDER_GRAPH_REMOVE_UNUSED_SHADERS_COMMAND, this)),
      mValidateGraphAction(CreateEditorCommand(RENDER_GRAPH_VALIDATE_COMMAND, this)),
      mBuildGraphAction(CreateEditorCommand(RENDER_GRAPH_BUILD_COMMAND, this)),
      mBuildPreviewGraphAction(CreateEditorCommand(RENDER_GRAPH_BUILD_PREVIEW_COMMAND, this)),
      mLivePreviewGraphAction(CreateEditorCommand(RENDER_GRAPH_LIVE_PREVIEW_COMMAND, this)),
      mCookGraphAction(CreateEditorCommand(RENDER_GRAPH_COOK_COMMAND, this)),
      mCancelGraphAction(CreateEditorCommand(RENDER_GRAPH_CANCEL_COMMAND, this)),
      mOptionsAction(CreateEditorCommand(TOOLS_OPTIONS_COMMAND, this)),
      mCommandPaletteAction(CreateEditorCommand(TOOLS_COMMAND_PALETTE_COMMAND, this)),
      mRunInContextAction(CreateEditorCommand(TOOLS_RUN_IN_CONTEXT_COMMAND, this)),
      mTabMovesFocusAction(CreateEditorCommand(EDITOR_TAB_MOVES_FOCUS_COMMAND, this)),
      mProjectSettingsAction(CreateEditorCommand(PROJECT_SETTINGS_COMMAND, this)),
      mResetLayoutAction(CreateEditorCommand(WINDOW_RESET_LAYOUT_COMMAND, this)),
      mFocusViewportAction(CreateEditorCommand(VIEW_FOCUS_VIEWPORT_COMMAND, this)),
      mBottomPanelAction(CreateEditorCommand(VIEW_BOTTOM_PANEL_COMMAND, this)),
      mCodeViewportAction(CreateEditorCommand(VIEW_CODE_VIEWPORT_COMMAND, this)),
      mRenderingWorkspaceAction(CreateEditorCommand(VIEW_RENDERING_WORKSPACE_COMMAND, this)),
      mSaveRenderingLayoutAction(CreateEditorCommand(VIEW_SAVE_RENDERING_LAYOUT_COMMAND, this)),
      mRestoreRenderingPresetAction(CreateEditorCommand(VIEW_RESTORE_RENDERING_PRESET_COMMAND, this)),
      mPreviousRenderingLayoutAction(CreateEditorCommand(VIEW_PREVIOUS_RENDERING_LAYOUT_COMMAND, this)),
      mFocusPaneAction(CreateEditorCommand(VIEW_FOCUS_PANE_COMMAND, this)),
      mFloatDocumentAction(CreateEditorCommand(WINDOW_FLOAT_DOCUMENT_COMMAND, this)),
      mDockDocumentAction(CreateEditorCommand(WINDOW_DOCK_DOCUMENT_COMMAND, this)),
      mTextComposition(new TextCompositionWatch(this)),
      mFastForwardAction(new QAction(QStringLiteral("Fast-forward"), this)),
      mPlaySettingsAction(new QAction(QStringLiteral("Play Settings..."), this)),
      mPlaySelectedSpawnAction(new QAction(QStringLiteral("Play From Selected Spawn"), this)),
      mPlayOnDeviceAction(new QAction(QStringLiteral("Play on &Device..."), this)),
      mPlayOnDeviceRepeatAction(new QAction(QStringLiteral("Deploy Current View to Device"), this))
{
    setWindowTitle(QStringLiteral("Ludus Editor"));
    setWindowIcon(MakeApplicationIcon());
    ApplyWorkspaceStyle(this);
    mProfilingDock->setObjectName(QStringLiteral("profilingDock"));
    BuildUi();
    connect(Configuration_, &ConfigurationWorkspace::OpenManifestRequested, this, [this](const QString& path) {
        if (mCodeArea->OpenFile(path, false) == true)
        {
            static_cast<void>(mDocuments->OpenDocument(mCodeArea));
        }
    });
#if !defined(Q_OS_WASM)
    connect(Configuration_,
            &ConfigurationWorkspace::ConfigurationValidatorChanged,
            Controller_,
            &EditorController::SetConfigurationValidator);
    connect(Controller_, &EditorController::StartupRecooked, this, [this]() {
        constexpr int RECOOK_NOTICE_MILLISECONDS = 6000;
        Configuration_->RefreshAfterRecook();
        statusBar()->showMessage(QStringLiteral("Recooked the saved startup configuration for launch."),
                                 RECOOK_NOTICE_MILLISECONDS);
    });
#endif
    setupProfiling();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    setupRayPaths();
#endif
#if !defined(Q_OS_WASM)
    QDockWidget* nativeDebugDock = new QDockWidget(QStringLiteral("Native Debugger"), this);
    nativeDebugDock->setObjectName(QStringLiteral("nativeDebuggerDock"));
    NativeDebugWorkspace* debugger = new NativeDebugWorkspace(*Controller_, *mCodeArea, nativeDebugDock);
    nativeDebugDock->setWidget(debugger);
    addDockWidget(Qt::BottomDockWidgetArea, nativeDebugDock);
    nativeDebugDock->hide();
    connect(debugger, &NativeDebugWorkspace::SourceRevealed, this, [this]() {
        static_cast<void>(mDocuments->OpenDocument(mCodeArea));
    });
#endif
#if !defined(Q_OS_WASM)
    setupRenderCallbacks();
#endif
    BuildMenus();
    // Apply saved shortcuts after creating every shell action.
    applyKeymap();
    InitializeWorkspace();
    connect(mWorldListsDock->toggleViewAction(), &QAction::triggered, this, [this]() {
        mShouldRestoreWorldLists = false;
    });
    if (Controller_->State().Document != DocumentState::ProjectLoaded && mWorldListsDock->isHidden() == false)
    {
        mShouldRestoreWorldLists = true;
        mWorldListsDock->hide();
    }
    connect(mDocuments, &DocumentWell::ActiveDocumentChanged, this, &MainWindow::renderActiveDocument);
    connect(mDocuments, &DocumentWell::LayoutChanged, this, &MainWindow::updateContextStrip);
    // Restore context after loading a saved layout and when a background build becomes cancellable.
    connect(mPinGraphToolbarAction, &QAction::toggled, this, &MainWindow::updateContextStrip);
    connect(mCancelGraphAction, &QAction::enabledChanged, this, &MainWindow::updateContextStrip);
    connect(mRenderGraphToolbar,
            &QToolBar::visibilityChanged,
            this,
            &MainWindow::updateContextStrip,
            Qt::QueuedConnection);
    updateContextStrip();
    connect(mProjectExplorer, &ProjectExplorer::OpenRequested, this, &MainWindow::openProjectItem);
    connect(mProjectExplorer, &ProjectExplorer::ActionRequested, this, &MainWindow::changeProjectItem);
    connect(mProjectExplorer, &ProjectExplorer::OpenAsTextRequested, this, [this](const QString& path) {
        openCodeFile(path, false);
    });
    connect(mProjectExplorer, &ProjectExplorer::RemoveRequested, this, &MainWindow::removeProjectItems);
    connect(World_, &WorldWorkspace::BrowseSequencesRequested, this, [this]() {
        showToolWindow(mProjectExplorerDock);
        mProjectExplorer->RevealCategory(ProjectItemKind::Sequence);
    });
    connect(World_, &WorldWorkspace::SequenceSaved, this, [this](const QString& path) {
        if (mProjectExplorer->GetFiles(ProjectItemKind::Sequence).contains(path) == false)
        {
            mProjectExplorer->Refresh();
        }
    });
    connect(Renderer_, &RendererWorkspace::DocumentChanged, this, [this]() {
        const RenderGraphDocument& graph = Renderer_->GetDocument();
        const QString path = QDir(graph.GetPackageRoot()).filePath(graph.GetRootGraph());
        if (graph.IsLoaded() == true && graph.IsBuiltIn() == false && QFileInfo(path).isFile() == true &&
            mProjectExplorer->GetFiles(ProjectItemKind::RenderGraph).contains(path) == false)
        {
            mProjectExplorer->Refresh();
        }
    });
    connect(World_, &WorldWorkspace::DocumentChanged, this, [this]() {
        if (QFileInfo(World_->Path()).isFile() == true &&
            mProjectExplorer->GetFiles(ProjectItemKind::World).contains(World_->Path()) == false)
        {
            mProjectExplorer->Refresh();
        }
    });
    connect(Renderer_, &RendererWorkspace::FocusViewRequested, mFocusViewportAction, &QAction::toggle);
    connect(World_, &WorldWorkspace::FocusViewportRequested, mFocusViewportAction, &QAction::toggle);
    connect(Renderer_, &RendererWorkspace::CodeViewportRequested, this, &MainWindow::showCodeAndViewport);
    connect(mErrorList, &ErrorList::EntryActivated, this, &MainWindow::activateErrorEntry);
    connect(Renderer_, &RendererWorkspace::UniformRepairRequested, this, [this]() {
        static_cast<void>(offerUniformRepair());
    });
    connect(Renderer_, &RendererWorkspace::ErrorListRequested, this, [this]() {
        showToolWindow(mErrorListDock);
        static_cast<void>(mErrorList->SelectFirstProblem());
    });
    connect(Renderer_, &RendererWorkspace::ErrorListEntryRequested, this, [this](const QString& code) {
        showToolWindow(mErrorListDock);
        if (mErrorList->SelectEntry(code) == false)
        {
            static_cast<void>(mErrorList->SelectFirstProblem());
        }
    });
    connect(mErrorList, &ErrorList::ProblemsReported, this, &MainWindow::revealErrorList);
    connect(World_, &WorldWorkspace::OpenProblemChanged, this, [this](const QString& path, const QString& message) {
        QList<ErrorListEntry> entries;
        if (message.isEmpty() == false)
        {
            ErrorListEntry entry;
            entry.Severity = ErrorListSeverity::Error;
            entry.Producer = ErrorListProducer::WorldOpen;
            entry.Code = QStringLiteral("WorldOpenFailed");
            entry.Description = message;
            entry.File = path;
            entry.Origin = QStringLiteral("World");
            entries.append(entry);
        }
        mErrorList->ReplaceEntries(ErrorListProducer::WorldOpen, entries);
    });
    mBuildErrorsTimer.setSingleShot(true);
    mBuildErrorsTimer.setInterval(BUILD_ERRORS_DELAY_MILLISECONDS);
    connect(&mBuildErrorsTimer, &QTimer::timeout, this, &MainWindow::renderBuildErrors);
    connect(Audio_, &AudioWorkspace::DocumentChanged, this, &MainWindow::RenderDocumentActions);
    connect(Content_, &ContentWorkspace::BusyChanged, this, &MainWindow::RenderCapabilities);
    connect(Content_, &ContentWorkspace::BusyChanged, this, &MainWindow::renderActivity);
    connect(Renderer_, &RendererWorkspace::CommandsChanged, this, &MainWindow::renderActivity);
    connect(Renderer_, &RendererWorkspace::JobFinished, this, &MainWindow::renderActivity);
    connect(Content_, &ContentWorkspace::CatalogChanged, Audio_, &AudioWorkspace::RefreshCatalog);
    connect(Audio_, &AudioWorkspace::ImportRequested, this, [this]() {
        showToolWindow(mContentDock);
        Content_->ChooseImport();
    });
    connect(Content_, &ContentWorkspace::OpenAudio, this, [this](const QString& id) {
        if (Audio_->OpenResource(id))
        {
            static_cast<void>(mDocuments->OpenDocument(mAudioDocument));
        }
    });
    connect(World_, &WorldWorkspace::DocumentChanged, this, &MainWindow::RenderDocumentActions);
    // A game in the viewport becomes controllable when the viewport shows its first frame.
    connect(World_, &WorldWorkspace::PlayInViewportChanged, this, &MainWindow::renderPlayProgress);
    connect(World_, &WorldWorkspace::PlayActionRequested, this, [this](PlayMode mode) {
        const auto& state = Controller_->State();
        const auto base = QFileInfo(state.DescriptorPath).absolutePath();
        const auto source = QDir(base).absoluteFilePath(state.Saved.SourceDir);
        const auto cwd = QDir(state.Saved.Version == 2 ? base : source).absoluteFilePath(state.Saved.RunCwd);
        const QString worldPath = QFileInfo(World_->Path()).canonicalFilePath();
        bool hasWorldArgument = false;
        for (qsizetype i = 0; i + 1 < state.Saved.RunArgs.size(); ++i)
        {
            if (state.Saved.RunArgs[i] == QStringLiteral("--level") && worldPath.isEmpty() == false &&
                QFileInfo(QDir(cwd).absoluteFilePath(state.Saved.RunArgs[i + 1])).canonicalFilePath() == worldPath)
            {
                hasWorldArgument = true;
                break;
            }
        }
#if defined(Q_OS_MACOS)
        if (hasWorldArgument == false && World_->Document().HasBuiltInSchema() == true)
        {
            playOpenWorld(mode);
            return;
        }
#endif
        if (state.Saved.Target.isEmpty() == true || hasWorldArgument == false)
        {
            StatusLabel_->setText(
                QStringLiteral("For a game World adapter, set the executable target and run "
                               "arguments to --level and this World path, then save Project settings."));
            return;
        }
        World_->SaveAndRequestPlay(mode);
    });
    connect(World_, &WorldWorkspace::PlayRequested, this, [this](PlayMode mode) {
        // The World workspace states a refusal and offers a separate window; Play never switches silently.
        QString address;
        const PlayWindow window = World_->PreparePlay(mode, address);
        if (window == PlayWindow::Unavailable)
        {
            StatusLabel_->setText(World_->GetPlayUnavailableText());
            return;
        }
        // A saved World adapter may render offscreen or use the hosted viewport.
        // The standalone Build and Launch command owns the external-window requirement.
        launchAfterPreview(LaunchAction::RunWithoutWindow, {}, false, address);
    });
    connect(Controller_, &EditorController::WorldPlayTraceStarted, World_, &WorldWorkspace::BeginSwitchTrace);
    connect(Controller_, &EditorController::WorldPlayTraceOutput, World_, &WorldWorkspace::AppendSwitchTrace);
    connect(Controller_, &EditorController::WorldPlayTraceEnded, World_, &WorldWorkspace::EndSwitchTrace);
    connect(World_, &WorldWorkspace::BehaviorScriptRequested, this, [this](const QString& asset, int line) {
        if (Scripts_->OpenAsset(asset, line) == true)
        {
            static_cast<void>(mDocuments->OpenDocument(Scripts_));
        }
        else
        {
            StatusLabel_->setText(QStringLiteral("Choose an entrypoint asset ID from the project Scripts package."));
        }
    });
    connect(World_, &WorldWorkspace::BehaviorResultRequested, this, [this](const QString& entity) {
        QTextDocument* document = Output_->document();
        const QString marker = entity + QStringLiteral(" / Interact Behavior asset ");
        QTextCursor result = document->find(marker, document->characterCount() - 1, QTextDocument::FindBackward);
        if (result.isNull() == true)
        {
            StatusLabel_->setText(
                QStringLiteral("Start Play and press E within reach of this entity to see its result."));
            return;
        }
        showToolWindow(OutputDock_);
        result.select(QTextCursor::LineUnderCursor);
        Output_->setTextCursor(result);
        Output_->centerCursor();
    });
    connect(World_, &WorldWorkspace::RenderParticipationRequested, this, [this](const QString& entity) {
        showToolWindow(mRenderPreviewDock);
        Renderer_->ShowObjectParticipation(entity, World_->Document().GetQualifiedEntityName(entity));
    });
    connect(Renderer_, &RendererWorkspace::WorldObjectRequested, this, [this](const QString& entity) {
        static_cast<void>(mDocuments->OpenDocument(World_));
        if (World_->SelectEntity(entity) == false)
        {
            StatusLabel_->setText(QStringLiteral("The open World no longer has %1. Choose another object and Show "
                                                 "Render Participation.")
                                      .arg(entity));
        }
    });
    connect(Scripts_, &ScriptWorkspace::DocumentChanged, this, &MainWindow::RenderDocumentActions);
    connect(Scripts_, &ScriptWorkspace::CookDiagnosticsChanged, this, [this]() {
        mErrorList->ReplaceEntries(ErrorListProducer::ScriptCook, Scripts_->GetCookEntries());
    });
    connect(Renderer_, &RendererWorkspace::DocumentChanged, this, &MainWindow::RenderDocumentActions);
    connect(Renderer_, &RendererWorkspace::DocumentChanged, this, &MainWindow::renderGraphCommands);
    connect(Renderer_, &RendererWorkspace::DocumentChanged, this, &MainWindow::RenderCapabilities);
    connect(Renderer_, &RendererWorkspace::JobFinished, this, &MainWindow::renderGraphErrors);
    connect(Renderer_, &RendererWorkspace::AnalysisDiagnosticsChanged, this, [this]() {
        mErrorList->ReplaceEntries(ErrorListProducer::Analysis, Renderer_->GetAnalysisEntries());
    });
    connect(Renderer_, &RendererWorkspace::RenderProblemChanged, this, &MainWindow::renderGraphErrors);
    connect(Renderer_, &RendererWorkspace::DocumentChanged, this, &MainWindow::renderGraphErrors);
    connect(Renderer_, &RendererWorkspace::CommandsChanged, this, &MainWindow::renderGraphCommands);
    connect(Renderer_, &RendererWorkspace::CommandsChanged, this, &MainWindow::RenderDocumentActions);
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget* before, QWidget* after) {
        LastEditedField_ = nullptr;
        disconnect(FocusUndoConnection_);
        disconnect(FocusRedoConnection_);
        if (auto* line = qobject_cast<QLineEdit*>(after))
        {
            FocusUndoConnection_ = connect(line, &QLineEdit::textChanged, this, &MainWindow::RenderDocumentActions);
        }
        else if (CodeEditor* codeOrNull = qobject_cast<CodeEditor*>(after); codeOrNull != nullptr)
        {
            FocusUndoConnection_ =
                connect(codeOrNull, &CodeEditor::HistoryAvailabilityChanged, this, &MainWindow::RenderDocumentActions);
        }
        else if (auto* plain = qobject_cast<QPlainTextEdit*>(after))
        {
            FocusUndoConnection_ =
                connect(plain, &QPlainTextEdit::undoAvailable, this, &MainWindow::RenderDocumentActions);
            FocusRedoConnection_ =
                connect(plain, &QPlainTextEdit::redoAvailable, this, &MainWindow::RenderDocumentActions);
        }
        if (Rendering_ == false && before == TargetBox_->lineEdit())
        {
            RenderFields();
        }
        RenderDocumentActions();
    });
    connect(Controller_, &EditorController::StateChanged, this, &MainWindow::OnStateChanged);
    // A platforms change rewrites ludus.platforms.json without a new project epoch: read it again on the next render.
    connect(Controller_, &EditorController::PlatformsChangeFinished, this, [this]() {
        mTargetPlatformsRecordPath.clear();
    });
    OnStateChanged();
}

MainWindow::~MainWindow()
{
    // Shader tabs outlive the References window during teardown; detach it first.
    Renderer_->SetReferencesWindow(nullptr);
    Renderer_->SetShaderUsagesWindow(nullptr);
    Renderer_->SetShaderTargetWindow(nullptr);
    Renderer_->SetShaderExplorerWindow(nullptr);
    Renderer_->SetProviderLibraryWindow(nullptr);
    // The project settings own the graph bindings the Renderer reads, and destroying a focused dock reports a focus
    // change. Stop both before the Renderer can follow one into bindings that are already gone.
    disconnect(qApp, nullptr, Renderer_, nullptr);
    Renderer_->SetGraphBindings(nullptr);
    // The Search tool window borrows the scope provider by reference, so destroy
    // the dock (and with it the tool window) before the non-QObject scope it used.
    delete mSearchDockOrNull;
    mSearchDockOrNull = nullptr;
    mSearchOrNull = nullptr;
    delete mSearchScopeOrNull;
    mSearchScopeOrNull = nullptr;
    // QWidget teardown changes focus and destroys children before QObject
    // disconnects receivers. Stop member callbacks while MainWindow is alive.
    disconnect(qApp, nullptr, this, nullptr);
    disconnect(Controller_, nullptr, this, nullptr);
    disconnect(FocusUndoConnection_);
    disconnect(FocusRedoConnection_);
    for (auto* child : findChildren<QObject*>())
    {
        disconnect(child, nullptr, this, nullptr);
    }
    // The preview panel is reparented into a dock and may die before its workspace.
    // Retire the graph consumer while its UI and the World producer are still alive.
    Renderer_->SetPreviewSource(nullptr);
    // The World's graph views borrow the Renderer, and the document well may delete the
    // Renderer first. Stop the World devices now so their frame reset reaches a live Renderer.
    World_->StopPreview();
}

void MainWindow::BuildMenus()
{
    QMenu* fileMenu = menuBar()->addMenu(QStringLiteral("&File"));
    OpenAction_ = fileMenu->addAction(QStringLiteral("&Open Project..."));
    OpenAction_->setShortcut(QKeySequence::Open);
#if defined(Q_OS_WASM)
    // Browsers that edit folders on disk remember the folder last opened; reopening asks for permission again.
    QAction* reopenFolder = fileMenu->addAction(QStringLiteral("Reopen Last Project Folder"));
    reopenFolder->setObjectName(QStringLiteral("reopenProjectFolderAction"));
    connect(reopenFolder, &QAction::triggered, this, [this]() {
        if (Controller_->Caps().CanOpen == false)
        {
            return;
        }
        const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
        ReopenBrowserProjectFolder(this, [this, epoch](const QString& path) {
            if (Controller_->State().ProjectEpoch == epoch)
            {
                OpenProjectPath(path);
            }
        });
    });
#endif
    auto* samples = fileMenu->addMenu(QStringLiteral("Open &Sample"));
    mSampleButtonOrNull->setMenu(samples);
    samples->setObjectName(QStringLiteral("openSampleMenu"));
    for (const auto& id : {QStringLiteral("cornell-box"),
                           QStringLiteral("live-edit-game"),
                           QStringLiteral("scripted-game"),
                           QStringLiteral("editor-sdk-project")})
    {
        auto* action = samples->addAction(id);
        connect(action, &QAction::triggered, this, [this, id]() {
            if (Controller_->Caps().CanOpen == false)
            {
                return;
            }
            QString descriptor;
            if (CopyEditorSample(id, descriptor) == false)
            {
                QMessageBox::warning(this,
                                     QStringLiteral("Open Sample"),
                                     QStringLiteral("Could not create a writable copy of the sample."));
                return;
            }
            OpenProjectPath(descriptor);
        });
    }
    // Render graphs open as documents, like a file in Visual Studio's File > New and Open.
    fileMenu->addSeparator();
    fileMenu->addAction(mNewGraphAction);
    fileMenu->addAction(mOpenGraphAction);
    connect(mNewGraphAction, &QAction::triggered, this, [this]() {
        if (Renderer_->PromptNewGraph() == true)
        {
            static_cast<void>(mDocuments->OpenDocument(Renderer_));
        }
    });
    connect(mOpenGraphAction, &QAction::triggered, this, [this]() {
        if (Renderer_->PromptOpenGraph() == true)
        {
            static_cast<void>(mDocuments->OpenDocument(Renderer_));
        }
    });
    fileMenu->addSeparator();
    RecentMenu_ = fileMenu->addMenu(QStringLiteral("Recent &Projects"));
    RecentMenu_->setObjectName(QStringLiteral("recentProjectsMenu"));
    connect(RecentMenu_, &QMenu::aboutToShow, this, &MainWindow::RenderRecentProjects);
    ClearRecentAction_ = fileMenu->addAction(QStringLiteral("Clear Recent Projects"));
    ClearRecentAction_->setObjectName(QStringLiteral("clearRecentProjectsAction"));
    connect(ClearRecentAction_, &QAction::triggered, Controller_, &EditorController::ClearRecentProjects);
    CloseProjectAction_ = fileMenu->addAction(QStringLiteral("Close Project"));
    CloseProjectAction_->setObjectName(QStringLiteral("closeProjectAction"));
    CloseProjectAction_->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+W")));
    connect(CloseProjectAction_, &QAction::triggered, this, &MainWindow::OnCloseProject);
    SaveAction_ = fileMenu->addAction(QStringLiteral("&Save Project Settings"));
    SaveAction_->setObjectName(QStringLiteral("document.save"));
    SaveAction_->setShortcut(QKeySequence::Save);
#if !defined(Q_OS_WASM)
    QAction* saveCode = fileMenu->addAction(QStringLiteral("Save All Code Files"));
    saveCode->setObjectName(QStringLiteral("document.saveAllCode"));
    saveCode->setEnabled(false);
    connect(saveCode, &QAction::triggered, this, [this]() { mCodeArea->SaveAllCodeBuffers(); });
    connect(mCodeArea, &CodeEditorArea::TabsChanged, saveCode, [this, saveCode]() {
        saveCode->setEnabled(mCodeArea->HasDirtyBuffers());
    });
#endif
    ReloadAction_ = fileMenu->addAction(QStringLiteral("&Reload"));
    auto* editMenu = menuBar()->addMenu(QStringLiteral("&Edit"));
    UndoAction_ = editMenu->addAction(QStringLiteral("&Undo"));
    RedoAction_ = editMenu->addAction(QStringLiteral("&Redo"));
    UndoAction_->setObjectName(QStringLiteral("document.undo"));
    RedoAction_->setObjectName(QStringLiteral("document.redo"));
    UndoAction_->setShortcut(QKeySequence::Undo);
    RedoAction_->setShortcuts(QKeySequence::keyBindings(QKeySequence::Redo));
    connect(UndoAction_, &QAction::triggered, this, &MainWindow::OnUndoRequested);
    connect(RedoAction_, &QAction::triggered, this, &MainWindow::OnRedoRequested);
    mHistoryActionOrNull = CreateEditorCommand(EDIT_HISTORY_COMMAND, this);
    editMenu->addAction(mHistoryActionOrNull);
    connect(mHistoryActionOrNull, &QAction::triggered, this, [this]() {
        if (mHistoryDockOrNull != nullptr && mHistoryPanelOrNull != nullptr)
        {
            showToolWindow(mHistoryDockOrNull);
            renderHistory();
            mHistoryPanelOrNull->GetList().setFocus(Qt::ShortcutFocusReason);
        }
    });
    editMenu->addSeparator();
    editMenu->addAction(mRemoveUnusedShadersAction);
    editMenu->addSeparator();
    editMenu->addAction(mTabMovesFocusAction);
    mTabMovesFocusAction->setChecked(IsCodeEditorTabMovingFocus());
    connect(mTabMovesFocusAction, &QAction::toggled, this, [this](bool isTabMovingFocus) {
        SetCodeEditorTabMovesFocus(isTabMovingFocus);
        statusBar()->showMessage(isTabMovingFocus == true ? QStringLiteral("Tab now moves focus out of code editors.")
                                                          : QStringLiteral("Tab now indents in code editors."),
                                 TAB_FOCUS_MESSAGE_MILLISECONDS);
    });
    connect(mRemoveUnusedShadersAction, &QAction::triggered, this, [this]() {
        static_cast<void>(Renderer_->RemoveUnusedShaders());
        renderGraphCommands();
    });
    // Visual Studio order: File, Edit, View, Project, Build, ..., Window, Help.
    QMenu* viewMenu = menuBar()->addMenu(QStringLiteral("&View"));

    QMenu* projectMenu = menuBar()->addMenu(QStringLiteral("&Project"));
    projectMenu->addAction(mProjectSettingsAction);
    QMenu* components = projectMenu->addMenu(QStringLiteral("Components"));
    components->addAction(QStringLiteral("New Tag Component…"), this, [this]() { World_->ShowNewProjectTag(); });
    QAction* projectTags =
        components->addAction(QStringLiteral("Project Tags…"), this, [this]() { World_->ShowProjectTags(); });
    projectTags->setObjectName(QStringLiteral("projectTagsAction"));
    World_->SetUnsavedTextSource(*mCodeArea, [](const QObject& context) {
        return static_cast<const CodeEditorArea&>(context).GetUnsavedPaths();
    });
    components->addAction(QStringLiteral("World Query…"), this, [this]() { World_->ShowWorldQuery(); });
    connect(mProjectSettingsAction, &QAction::triggered, this, [this]() {
        static_cast<void>(mDocuments->OpenDocument(ProjectSettings_));
    });
    NewProjectAction_ = new QAction(QStringLiteral("&New Project..."), this);
    fileMenu->insertAction(OpenAction_, NewProjectAction_);
    NewProjectAction_->setShortcut(QKeySequence::New);
    // The Project menu shares the same action and capability gate.
    projectMenu->addAction(NewProjectAction_);
    NewProjectAction_->setObjectName(QStringLiteral("newProjectAction"));
    CheckSetupAction_ = projectMenu->addAction(QStringLiteral("&Check Setup"));
    CheckSetupAction_->setObjectName(QStringLiteral("checkSetupAction"));
    SetupProjectAction_ = projectMenu->addAction(QStringLiteral("&Repair Project Setup..."));
    SetupProjectAction_->setObjectName(QStringLiteral("setupProjectAction"));
    connect(NewProjectAction_, &QAction::triggered, this, &MainWindow::OnNewProject);
    connect(CheckSetupAction_, &QAction::triggered, Controller_, &EditorController::CheckProjectSetup);
    connect(SetupProjectAction_, &QAction::triggered, this, &MainWindow::OnSetupProject);

#if defined(Q_OS_WASM)
    SaveAction_->setText(QStringLiteral("Save and &Download Project Folder"));
    ExportProjectAction_ = fileMenu->addAction(QStringLiteral("Download Project Folder..."));
    connect(ExportProjectAction_, &QAction::triggered, this, [this]() { static_cast<void>(SaveProjectSettings()); });
#endif
    QMenu* buildMenu = menuBar()->addMenu(QStringLiteral("&Build"));
    ConfigureAction_ = buildMenu->addAction(QStringLiteral("&Configure / Refresh Targets"));
    // Each command that starts the game says what it starts (see the toolbar below): Build Game compiles only,
    // Launch runs the built program on its own, Debug runs it under RAD, and Live Play (Play menu) runs it in
    // an editor session that can pause, inspect and reload code. Render-graph shaders compile separately.
    BuildAction_ = buildMenu->addAction(QStringLiteral("&Build Game"));
    BuildAction_->setObjectName(QStringLiteral("buildGameAction"));
    BuildAction_->setToolTip(QStringLiteral("Compile the game's code with the saved build profile. Nothing starts."));
    BuildRunAction_ = buildMenu->addAction(QStringLiteral("Build and La&unch"));
    BuildRunAction_->setObjectName(QStringLiteral("buildLaunchAction"));
#if defined(Q_OS_MACOS)
    BuildRunAction_->setToolTip(QStringLiteral("Build the selected game target and wait for its window to open."));
    mBuildRunWithoutWindowActionOrNull = buildMenu->addAction(QStringLiteral("Build and Run Without a Window"));
    mBuildRunWithoutWindowActionOrNull->setObjectName(QStringLiteral("buildRunWithoutWindowAction"));
    mBuildRunWithoutWindowActionOrNull->setToolTip(
        QStringLiteral("Build and run a target that is intended to work without a window."));
    connect(mBuildRunWithoutWindowActionOrNull, &QAction::triggered, this, [this]() {
        launchAfterPreview(LaunchAction::RunWithoutWindow);
    });
#else
    BuildRunAction_->setToolTip(QStringLiteral("Build the game, then start it as its own program, the way "
                                               "players run it. Use Live Play to edit it while it runs."));
#endif
    BuildDebugAction_ = buildMenu->addAction(QStringLiteral("Build && &Debug in RAD..."));
    BuildDebugAction_->setObjectName(QStringLiteral("buildDebugAction"));
    BuildDebugAction_->setToolTip(
        QStringLiteral("Build the game, then start it in the RAD debugger. Optional setup is offered when missing."));
    BuildDebugAction_->setShortcut(QKeySequence(Qt::Key_F5));
    connect(BuildDebugAction_, &QAction::triggered, this, [this]() { launchAfterPreview(LaunchAction::Debug); });
    connect(Controller_, &EditorController::DebuggerSetupRequested, this, &MainWindow::OnDebuggerSetupRequested);
    connect(Controller_, &EditorController::WorldGraphUnavailable, this, &MainWindow::onWorldGraphUnavailable);
    connect(Controller_, &EditorController::ProjectUpdateOffered, this, &MainWindow::offerProjectUpdate);
    connect(Controller_, &EditorController::ProjectUpdateFailed, this, [this](const QString& message) {
        QMessageBox::warning(this, QStringLiteral("Project Update Failed"), message);
    });
    connect(Controller_, &EditorController::CiPinOffered, this, &MainWindow::OnCiPinOffered);
    connect(Controller_, &EditorController::CiPinFinished, this, &MainWindow::OnCiPinFinished);
    connect(Controller_, &EditorController::ReleaseEngineOffered, this, &MainWindow::onReleaseEngineOffered);
    StopAction_ = buildMenu->addAction(QStringLiteral("&Stop"));
    StopAction_->setToolTip(QStringLiteral("Stop the running build, game or Live Play session."));
    // Render-graph commands: one QAction each, shared with the Render Graph toolbar.
    buildMenu->addSeparator();
    for (QAction* action : {mValidateGraphAction,
                            mBuildGraphAction,
                            mBuildPreviewGraphAction,
                            mLivePreviewGraphAction,
                            mCookGraphAction,
                            mCancelGraphAction})
    {
        buildMenu->addAction(action);
    }
    connect(mValidateGraphAction, &QAction::triggered, this, [this]() {
        static_cast<void>(Renderer_->Validate());
        renderGraphCommands();
    });
    connect(mBuildGraphAction, &QAction::triggered, this, [this]() {
        static_cast<void>(Renderer_->Build());
        renderGraphCommands();
    });
    connect(mBuildPreviewGraphAction, &QAction::triggered, this, [this]() {
        // The rendering split already shows the result beside the edits.
        if (isRenderingWorkspaceVisible() == false)
        {
            mRenderPreviewDock->show();
            mRenderPreviewDock->raise();
        }
        static_cast<void>(Renderer_->BuildAndPreview());
        renderGraphCommands();
    });
    connect(mCookGraphAction, &QAction::triggered, this, [this]() {
        static_cast<void>(Renderer_->CookRuntime());
        renderGraphCommands();
    });
    connect(mCancelGraphAction, &QAction::triggered, this, [this]() {
        Renderer_->CancelJob();
        renderGraphCommands();
    });
    // The Renderer document owns Live Preview; the toggle shows its state, including when
    // Cancel or a project change turns it off or an enable request is refused.
    connect(mLivePreviewGraphAction, &QAction::toggled, this, [this](bool isEnabled) {
        Renderer_->SetLivePreview(isEnabled);
        const QSignalBlocker blocker(mLivePreviewGraphAction);
        mLivePreviewGraphAction->setChecked(Renderer_->IsLivePreviewEnabled());
    });
    connect(Renderer_, &RendererWorkspace::LivePreviewChanged, this, [this](bool isEnabled) {
        const QSignalBlocker blocker(mLivePreviewGraphAction);
        mLivePreviewGraphAction->setChecked(isEnabled);
    });

    // Toolbars use short text labels (QAction::iconText) so every command stays readable
    // in a 1280-pixel window; menus and tooltips keep the full names. The primary commands also
    // carry an icon beside their label (see usePrimaryIcons below).
    mStandardToolbar->setObjectName(QStringLiteral("standardToolbar"));
    mStandardToolbar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    addToolBar(mStandardToolbar);
    OpenAction_->setIconText(QStringLiteral("Open"));
    SaveAction_->setIconText(QStringLiteral("Save"));
    // Groups: File (Open, Save) and History (Undo, Redo), told apart by a separator.
    mStandardToolbar->addAction(OpenAction_);
    mStandardToolbar->addAction(SaveAction_);
    mStandardToolbar->addSeparator();
    mStandardToolbar->addAction(UndoAction_);
    mStandardToolbar->addAction(RedoAction_);
    mStandardToolbar->addSeparator();
    mStandardToolbar->addAction(mCommandPaletteAction);
    GameToolbar_ = addToolBar(QStringLiteral("Play and Build"));
    GameToolbar_->setObjectName(QStringLiteral("gameToolbar"));
    GameToolbar_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    BuildAction_->setIconText(QStringLiteral("Build Game"));
    BuildRunAction_->setIconText(QStringLiteral("Launch"));
    BuildDebugAction_->setIconText(QStringLiteral("Debug"));

    QMenu* releaseMenu = menuBar()->addMenu(QStringLiteral("&Release"));
    SetupReleaseAction_ = releaseMenu->addAction(QStringLiteral("Set Up &Releases..."));
    PackageReleaseAction_ = releaseMenu->addAction(QStringLiteral("&Package Release..."));
#if defined(Q_OS_MACOS)
    SetupReleaseAction_->setToolTip(QStringLiteral(
        "Build an ad-hoc signed macOS app. Developer ID signing and notarization require a separate workflow."));
    PackageReleaseAction_->setToolTip(SetupReleaseAction_->toolTip());
#endif
    connect(SetupReleaseAction_, &QAction::triggered, this, &MainWindow::OnSetupRelease);
    connect(PackageReleaseAction_, &QAction::triggered, this, &MainWindow::OnPackageRelease);
    QMenu* playMenu = menuBar()->addMenu(QStringLiteral("&Play"));
    PlayAction_ = playMenu->addAction(QStringLiteral("Build and Start &Live Play"));
    PlayAction_->setObjectName(QStringLiteral("play.start"));
    PlayAction_->setIconText(QStringLiteral("Live Play"));
    PlayAction_->setToolTip(QStringLiteral("Build the game, then play it in an editor session where you "
                                           "can pause, step, inspect values and reload changed code."));
#if defined(Q_OS_WASM)
    PlayAction_->setText(QStringLiteral("Play Web Sample"));
    PlayAction_->setToolTip(
        QStringLiteral("Play the shipped web build. Workspace source edits require a desktop rebuild."));
#endif
#if defined(Q_OS_MACOS)
    PlayAction_->setToolTip(PlayAction_->toolTip() +
                            QStringLiteral(" Uses the saved macOS Debug or Development profile."));
    BuildDebugAction_->setToolTip(QStringLiteral("RAD debugging is available on Linux x64 only."));
#endif
    mLivePlayToolTip = PlayAction_->toolTip();
    BuildReloadAction_ = playMenu->addAction(QStringLiteral("Build and Reload Code"));
    BuildReloadAction_->setObjectName(QStringLiteral("play.reload"));
    BuildReloadAction_->setIconText(QStringLiteral("Reload Code"));
    AutoReloadAction_ = playMenu->addAction(QStringLiteral("Automatically Reload Source Changes"));
    AutoReloadAction_->setCheckable(true);
    connect(AutoReloadAction_, &QAction::toggled, Controller_, &EditorController::SetAutoReload);
    ReloadAssetAction_ = playMenu->addAction(QStringLiteral("Reload Frame-clear Configuration..."));
    connect(ReloadAssetAction_, &QAction::triggered, this, [this]() {
        const auto directory = QFileInfo(Controller_->State().DescriptorPath).absolutePath();
        const auto path = QFileDialog::getOpenFileName(this,
                                                       QStringLiteral("Frame-clear configuration"),
                                                       directory,
                                                       QStringLiteral("JSON configuration (*.json)"));
        if (path.isEmpty() == false)
        {
            Controller_->ReloadClearConfiguration(path);
        }
    });
    PauseAction_ = playMenu->addAction(QStringLiteral("Pause"));
    PauseAction_->setObjectName(QStringLiteral("play.pause"));
    PauseAction_->setToolTip(QStringLiteral("Pause the running Live Play session. Available while Live Play runs."));
    StepAction_ = playMenu->addAction(QStringLiteral("Step"));
    StepAction_->setObjectName(QStringLiteral("play.step"));
    ResumeAction_ = playMenu->addAction(QStringLiteral("Resume"));
    ResumeAction_->setObjectName(QStringLiteral("play.resume"));
    playMenu->addAction(mFastForwardAction);
    mFastForwardAction->setObjectName(QStringLiteral("playFastForward"));
    mFastForwardAction->setIconText(QStringLiteral("Fast-forward"));
    mFastForwardAction->setCheckable(true);
    RefreshPropertiesAction_ = playMenu->addAction(QStringLiteral("Refresh Inspector"));
    auto* details = playMenu->addAction(QStringLiteral("Refresh Session Details"));
    connect(details, &QAction::triggered, Controller_, &EditorController::RefreshSessionDetails);
    UndoSessionAction_ = playMenu->addAction(QStringLiteral("Undo Session Edit"));
    RedoSessionAction_ = playMenu->addAction(QStringLiteral("Redo Session Edit"));
    playMenu->addSeparator();
    UndoTuningAction_ = playMenu->addAction(QStringLiteral("Undo Tuning Document Edit"));
    RedoTuningAction_ = playMenu->addAction(QStringLiteral("Redo Tuning Document Edit"));
    SaveTuningAction_ = playMenu->addAction(QStringLiteral("Save Tuning Document"));
    DiscardTuningAction_ = playMenu->addAction(QStringLiteral("Discard Tuning Draft"));
    connect(UndoSessionAction_, &QAction::triggered, Controller_, &EditorController::UndoSessionEdit);
    connect(RedoSessionAction_, &QAction::triggered, Controller_, &EditorController::RedoSessionEdit);
    connect(UndoTuningAction_, &QAction::triggered, Controller_, &EditorController::UndoTuningDocument);
    connect(RedoTuningAction_, &QAction::triggered, Controller_, &EditorController::RedoTuningDocument);
    connect(SaveTuningAction_, &QAction::triggered, Controller_, &EditorController::SaveTuningDocument);
    connect(DiscardTuningAction_, &QAction::triggered, Controller_, &EditorController::DiscardTuningDocumentDraft);
    connect(PlayAction_, &QAction::triggered, this, [this]() {
#if defined(Q_OS_WASM)
        Controller_->Play();
#else
        if (hasCustomGamePlay() == true)
        {
            launchAfterPreview(LaunchAction::Play);
            return;
        }
        playProject();
#endif
    });
    // Project Play without a custom game: change the saved start, or try a spawn without changing it.
    playMenu->insertAction(BuildReloadAction_, mPlaySelectedSpawnAction);
    playMenu->insertAction(BuildReloadAction_, mPlaySettingsAction);
    playMenu->insertAction(BuildReloadAction_, mPlayOnDeviceAction);
    playMenu->insertAction(BuildReloadAction_, mPlayOnDeviceRepeatAction);
    playMenu->insertSeparator(BuildReloadAction_);
    mPlaySettingsAction->setObjectName(QStringLiteral("play.settings"));
    mPlaySettingsAction->setToolTip(QStringLiteral("Choose the Starting World, spawn and renderer that Play uses. "
                                                   "The choice is saved with the project."));
    mPlaySelectedSpawnAction->setObjectName(QStringLiteral("play.selectedSpawn"));
    mPlaySelectedSpawnAction->setToolTip(QStringLiteral("Play the open World's latest applied snapshot (including "
                                                        "unsaved edits) from the selected First Person Player. The "
                                                        "project's saved start does not change."));
    mPlayOnDeviceAction->setObjectName(QStringLiteral("play.device"));
    mPlayOnDeviceAction->setToolTip(
        QStringLiteral("Prepare the current World viewport and active render graph for a paired physical iPad, "
                       "deploy it and wait for a matching first frame. Leaves Play, Release and authored files "
                       "unchanged."));
    mPlayOnDeviceRepeatAction->setObjectName(QStringLiteral("play.deviceRepeat"));
    mPlayOnDeviceRepeatAction->setToolTip(
        QStringLiteral("Immediately deploy the current viewport view to the last configured iPad and profile."));
    connect(mPlaySettingsAction, &QAction::triggered, this, [this]() { runPlaySetup(false, {}); });
    // Enabled only where the built-in player runs; launchBuiltInWorld reports anything else that blocks it.
    connect(mPlaySelectedSpawnAction, &QAction::triggered, this, [this]() { playOpenWorld(World_->GetPlayMode()); });
    connect(mPlayOnDeviceAction, &QAction::triggered, this, [this]() { openPlayOnDevice(false); });
    connect(mPlayOnDeviceRepeatAction, &QAction::triggered, this, [this]() { openPlayOnDevice(true); });
    connect(BuildReloadAction_, &QAction::triggered, this, [this]() {
        if (Scripts_->ConfirmDiscard())
        {
            Controller_->BuildReload();
        }
    });
    connect(PauseAction_, &QAction::triggered, this, [this]() { Controller_->PlayCommand(QStringLiteral("Pause")); });
    connect(StepAction_, &QAction::triggered, this, [this]() { Controller_->PlayCommand(QStringLiteral("Step")); });
    connect(ResumeAction_, &QAction::triggered, this, [this]() { Controller_->PlayCommand(QStringLiteral("Resume")); });
    connect(mFastForwardAction, &QAction::triggered, Controller_, &EditorController::TogglePlayFastForward);
    connect(RefreshPropertiesAction_, &QAction::triggered, Controller_, &EditorController::RefreshProperties);

    // The toolbar row never changes with the active document, so nothing moves under the pointer when tabs
    // change. Global groups come first, in workflow order: File and History, then the game's Play group (Play,
    // Pause or Resume, Stop) and its Build group, then the render graph's validation and shader tools. The only
    // contextual group is the Live Play session's, which appears last, after everything else, while a session runs
    // (RenderCapabilities).
    //
    // Play leads its group and is the one toolbar command drawn in the accent: it is how the game is normally
    // tried. Pause and Resume share one place beside it (RenderCapabilities shows one of them), so the row keeps
    // its width when a session starts or pauses. Building, launching the game as its own program and debugging it
    // are less frequent, so they are one split button: it builds, and its arrow lists the ways to build and start.
    GameToolbar_->addAction(PlayAction_);
    GameToolbar_->addAction(PauseAction_);
    GameToolbar_->addAction(ResumeAction_);
    GameToolbar_->addAction(StopAction_);
    GameToolbar_->addSeparator();
    QToolButton* gameBuildButton = new QToolButton(GameToolbar_);
    gameBuildButton->setObjectName(QStringLiteral("gameBuildButton"));
    gameBuildButton->setDefaultAction(BuildAction_);
    gameBuildButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    gameBuildButton->setPopupMode(QToolButton::MenuButtonPopup);
    QMenu* gameBuildMenu = new QMenu(gameBuildButton);
    gameBuildMenu->setObjectName(QStringLiteral("gameBuildMenu"));
    gameBuildMenu->setToolTipsVisible(true);
    gameBuildMenu->addAction(BuildAction_);
    gameBuildMenu->addSeparator();
    gameBuildMenu->addAction(BuildRunAction_);
#if defined(Q_OS_MACOS)
    gameBuildMenu->addAction(mBuildRunWithoutWindowActionOrNull);
#endif
    gameBuildMenu->addAction(BuildDebugAction_);
    gameBuildButton->setMenu(gameBuildMenu);
    GameToolbar_->addWidget(gameBuildButton);

    // The Render Graph group is global like the game's: its commands act on the project's render graph, which
    // also draws the World viewport, and they work from every tab (menu and shortcuts included).
    mRenderGraphToolbar->setObjectName(QStringLiteral("renderGraphToolbar"));
    mRenderGraphToolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mRenderGraphToolbar->setIconSize(QSize(EDITOR_ICON_SIZE, EDITOR_ICON_SIZE));
    mValidateGraphAction->setIcon(GetEditorIcon(EditorIcon::Validate));
    mBuildGraphAction->setIcon(GetEditorIcon(EditorIcon::Build));
    mBuildPreviewGraphAction->setIcon(GetEditorIcon(EditorIcon::Preview));
    mLivePreviewGraphAction->setIcon(GetEditorIcon(EditorIcon::LivePreview));
    mCancelGraphAction->setIcon(GetEditorIcon(EditorIcon::Cancel));
    addToolBar(mRenderGraphToolbar);
    mRenderGraphToolbar->addAction(mValidateGraphAction);
    // Compile Shaders and Build & Preview are one split button: the button compiles the graph's shaders and its
    // arrow offers Build & Preview. Live Preview is a separate toggle that shows its state.
    QToolButton* buildButton = new QToolButton(mRenderGraphToolbar);
    buildButton->setObjectName(QStringLiteral("renderGraphBuildButton"));
    buildButton->setDefaultAction(mBuildGraphAction);
    buildButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    buildButton->setPopupMode(QToolButton::MenuButtonPopup);
    QMenu* buildSplitMenu = new QMenu(buildButton);
    buildSplitMenu->setObjectName(QStringLiteral("renderGraphBuildMenu"));
    buildSplitMenu->addAction(mBuildGraphAction);
    buildSplitMenu->addAction(mBuildPreviewGraphAction);
    buildButton->setMenu(buildSplitMenu);
    mRenderGraphToolbar->addWidget(buildButton);
    mRenderGraphToolbar->addAction(mLivePreviewGraphAction);
    // Cancel shows only while a graph job runs or a build is pending. Its own toolbar item hides it without hiding
    // the shared command from the Build menu or disabling the command's shortcut.
    QToolButton* cancelGraphButton = new QToolButton(mRenderGraphToolbar);
    cancelGraphButton->setObjectName(QStringLiteral("renderGraphCancelButton"));
    cancelGraphButton->setAutoRaise(true);
    cancelGraphButton->setFocusPolicy(Qt::NoFocus);
    cancelGraphButton->setIconSize(mRenderGraphToolbar->iconSize());
    connect(mRenderGraphToolbar, &QToolBar::iconSizeChanged, cancelGraphButton, &QToolButton::setIconSize);
    mCancelGraphAction->setToolTip(QStringLiteral("Cancel Render Graph Job. ") + mCancelGraphAction->toolTip());
    cancelGraphButton->setDefaultAction(mCancelGraphAction);
    cancelGraphButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
    cancelGraphButton->setAccessibleName(QStringLiteral("Cancel Render Graph Job"));
    QAction* cancelToolbarItem = mRenderGraphToolbar->addWidget(cancelGraphButton);
    cancelToolbarItem->setVisible(mCancelGraphAction->isEnabled());
    connect(mCancelGraphAction, &QAction::enabledChanged, cancelToolbarItem, [cancelToolbarItem](bool isEnabled) {
        cancelToolbarItem->setVisible(isEnabled);
    });

    // The Live Play session's commands only mean something while a session runs or is paused, so their toolbar
    // shows only then (RenderCapabilities). It sits after every global group, so appearing moves nothing.
    mSessionToolbar->setObjectName(QStringLiteral("sessionToolbar"));
    mSessionToolbar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    addToolBar(mSessionToolbar);
    mSessionToolbar->addAction(StepAction_);
    mSessionToolbar->addAction(mFastForwardAction);
    mSessionToolbar->addAction(BuildReloadAction_);
    mSessionToolbar->hide();

    // One icon set for every toolbar command (docs/architecture/editor-art-direction.md, Iconography). Primary
    // commands show their icon beside the label; secondary commands that sit in a run of peers (Undo, Redo, Pause,
    // Step, Resume, Fast-forward) are icon-only and keep their name and shortcut in the tooltip. The action keeps its
    // icon for menus; only its toolbar button changes style.
    const auto useIcon = [](QToolBar* toolbar, QAction* action, EditorIcon icon, Qt::ToolButtonStyle style) {
        action->setIcon(GetEditorIcon(icon));
        QToolButton* button = qobject_cast<QToolButton*>(toolbar->widgetForAction(action));
        if (button != nullptr)
        {
            button->setToolButtonStyle(style);
        }
    };
    for (QToolBar* toolbar : {mStandardToolbar, GameToolbar_, mSessionToolbar})
    {
        toolbar->setIconSize(QSize(EDITOR_ICON_SIZE, EDITOR_ICON_SIZE));
    }
    const Qt::ToolButtonStyle labelled = Qt::ToolButtonTextBesideIcon;
    const Qt::ToolButtonStyle iconOnly = Qt::ToolButtonIconOnly;
    useIcon(mStandardToolbar, OpenAction_, EditorIcon::OpenProject, labelled);
    useIcon(mStandardToolbar, SaveAction_, EditorIcon::Save, labelled);
    useIcon(mStandardToolbar, UndoAction_, EditorIcon::Undo, iconOnly);
    useIcon(mStandardToolbar, RedoAction_, EditorIcon::Redo, iconOnly);
    useIcon(mStandardToolbar, mCommandPaletteAction, EditorIcon::Search, labelled);
    // Build Game, Build and Launch (and, on macOS, Build and Run Without a Window) and Debug sit in the Build split
    // button; their icons show in its menu.
    BuildAction_->setIcon(GetEditorIcon(EditorIcon::Build));
    BuildRunAction_->setIcon(GetEditorIcon(EditorIcon::Run));
#if defined(Q_OS_MACOS)
    // A windowless run shows its results in Output.
    mBuildRunWithoutWindowActionOrNull->setIcon(GetEditorIcon(EditorIcon::Output));
#endif
    BuildDebugAction_->setIcon(GetEditorIcon(EditorIcon::Debug));
    useIcon(GameToolbar_, PlayAction_, EditorIcon::Play, labelled);
    PlayAction_->setIcon(GetEditorAccentIcon(EditorIcon::Play));
    useIcon(GameToolbar_, PauseAction_, EditorIcon::Pause, iconOnly);
    useIcon(GameToolbar_, ResumeAction_, EditorIcon::Play, iconOnly);
    useIcon(GameToolbar_, StopAction_, EditorIcon::Stop, labelled);
    useIcon(mSessionToolbar, StepAction_, EditorIcon::Step, iconOnly);
    useIcon(mSessionToolbar, mFastForwardAction, EditorIcon::Profiling, iconOnly);
    useIcon(mSessionToolbar, BuildReloadAction_, EditorIcon::ReloadCode, labelled);

    // Output commands live on the Output tool window's own toolbar.
    ClearAction_ = new QAction(QStringLiteral("&Clear Output"), this);
    ClearAction_->setObjectName(QStringLiteral("output.clear"));
    ClearAction_->setIconText(QStringLiteral("Clear"));
    CopyAction_ = new QAction(QStringLiteral("Copy &Job Details"), this);
    CopyAction_->setObjectName(QStringLiteral("output.copyJobDetails"));
    QToolBar* outputTools = OutputDock_->findChild<QToolBar*>(QStringLiteral("outputToolbar"));
    LUDUS_REQUIRE(outputTools != nullptr);
    ClearAction_->setIcon(GetEditorIcon(EditorIcon::Clear));
    CopyAction_->setIcon(GetEditorIcon(EditorIcon::Copy));
    outputTools->setIconSize(QSize(EDITOR_ICON_SIZE, EDITOR_ICON_SIZE));
    outputTools->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    outputTools->addAction(ClearAction_);
    outputTools->addAction(CopyAction_);

    // View shows and focuses one tool window (Visual Studio's View menu).
    const auto addToolWindowCommand = [this, viewMenu](const EditorCommand& command, QDockWidget* dock) {
        QAction* action = CreateEditorCommand(command, this);
        connect(action, &QAction::triggered, this, [this, dock]() { showToolWindow(dock); });
        viewMenu->addAction(action);
    };
    addToolWindowCommand(VIEW_PROJECT_EXPLORER_COMMAND, mProjectExplorerDock);
    addToolWindowCommand(VIEW_PROPERTIES_COMMAND, mPropertiesDock);
    addToolWindowCommand(VIEW_CONTENT_COMMAND, mContentDock);
    viewMenu->addAction(mHistoryActionOrNull);
    // The Search tool window (CE07) gets a plain View-menu entry so it is
    // discoverable; its keymap binding (Find in Files) is added with the keymap
    // profiles in M2 batch 6, not here, to avoid a premature shortcut collision.
    if (mSearchDockOrNull != nullptr)
    {
        QAction* searchAction = new QAction(QStringLiteral("&Search"), this);
        searchAction->setObjectName(QStringLiteral("viewSearchToolWindow"));
        connect(searchAction, &QAction::triggered, this, [this]() {
            showToolWindow(mSearchDockOrNull);
            if (mSearchOrNull != nullptr)
            {
                mSearchOrNull->FocusQuery();
            }
        });
        viewMenu->addAction(searchAction);
    }
    if (mReferencesDockOrNull != nullptr)
    {
        QAction* referencesAction = new QAction(QStringLiteral("&References"), this);
        referencesAction->setObjectName(QStringLiteral("viewReferencesToolWindow"));
        connect(referencesAction, &QAction::triggered, this, [this]() { showToolWindow(mReferencesDockOrNull); });
        viewMenu->addAction(referencesAction);
    }
    viewMenu->addSeparator();
    addToolWindowCommand(VIEW_OUTPUT_COMMAND, OutputDock_);
    addToolWindowCommand(VIEW_ERROR_LIST_COMMAND, mErrorListDock);
#if !defined(Q_OS_WASM)
    QDockWidget* nativeDebugDockOrNull = findChild<QDockWidget*>(QStringLiteral("nativeDebuggerDock"));
    if (nativeDebugDockOrNull != nullptr)
    {
        addToolWindowCommand(VIEW_NATIVE_DEBUGGER_COMMAND, nativeDebugDockOrNull);
    }
    QAction* logicAction = CreateEditorCommand(VIEW_LOGIC_COMMAND, this);
    connect(logicAction, &QAction::triggered, this, &MainWindow::showRenderCallbacks);
    viewMenu->addAction(logicAction);
#endif
    addToolWindowCommand(VIEW_LIVE_INSPECTOR_COMMAND, InspectorDock_);
    addToolWindowCommand(VIEW_TIMING_COMMAND, TimingDock_);
    addToolWindowCommand(VIEW_PROFILING_COMMAND, mProfilingDock);
    viewMenu->addSeparator();
    addToolWindowCommand(VIEW_RENDER_PREVIEW_COMMAND, mRenderPreviewDock);
    QMenu* shaders = viewMenu->addMenu(QStringLiteral("Shader Tools"));
    const auto addShaderTool = [this,
                                shaders](QLatin1StringView objectName, QDockWidget* dockOrNull, const QString& label) {
        if (dockOrNull != nullptr)
        {
            QAction* action = shaders->addAction(label, this, [this, dockOrNull]() { showToolWindow(dockOrNull); });
            action->setObjectName(objectName);
        }
    };
    addShaderTool(QLatin1StringView("viewShaderExplorerToolWindow"),
                  mShaderExplorerDockOrNull,
                  QStringLiteral("Shader E&xplorer"));
    addShaderTool(QLatin1StringView("viewAlgorithmLibraryToolWindow"),
                  mProviderLibraryDockOrNull,
                  QStringLiteral("Al&gorithm Library"));
    addShaderTool(QLatin1StringView("viewShaderUsagesToolWindow"), mShaderUsagesDockOrNull, QStringLiteral("&Used By"));
    addShaderTool(QLatin1StringView("viewShaderTargetToolWindow"),
                  mShaderTargetDockOrNull,
                  QStringLiteral("Tar&get Code"));
    shaders->menuAction()->setVisible(shaders->isEmpty() == false);
    viewMenu->addSeparator();
    QMenu* toolbars = viewMenu->addMenu(QStringLiteral("&Toolbars"));
    for (QToolBar* toolbar : {mStandardToolbar, GameToolbar_})
    {
        toolbars->addAction(toolbar->toggleViewAction());
    }
    mPinGraphToolbarAction->setObjectName(QStringLiteral("view.pinGraphToolbar"));
    mPinGraphToolbarAction->setCheckable(true);
    mPinGraphToolbarAction->setStatusTip(QStringLiteral("Keep shader controls visible outside graph and shader tabs."));
    toolbars->addAction(mPinGraphToolbarAction);
    viewMenu->addSeparator();
    viewMenu->addAction(mBottomPanelAction);
    // Triggering follows what is on screen, not the action's own check state, which a dock closed by its title bar
    // button would otherwise leave stale.
    connect(mBottomPanelAction, &QAction::triggered, this, [this]() {
        setBottomPanelVisible(isBottomPanelVisible() == false);
    });
    for (QDockWidget* dock : getToolWindows())
    {
        if (dock == nullptr)
        {
            continue;
        }
        connect(dock, &QDockWidget::visibilityChanged, this, &MainWindow::syncBottomPanelAction);
        connect(dock, &QDockWidget::dockLocationChanged, this, &MainWindow::syncBottomPanelAction);
    }
    viewMenu->addAction(mRenderingWorkspaceAction);
    connect(mRenderingWorkspaceAction, &QAction::triggered, this, &MainWindow::showRenderingWorkspace);
    buildRenderingLayoutMenu(viewMenu);
    viewMenu->addAction(mCodeViewportAction);
    connect(mCodeViewportAction, &QAction::triggered, this, &MainWindow::showCodeAndViewport);
    viewMenu->addAction(mFocusViewportAction);
    connect(mFocusViewportAction, &QAction::toggled, this, &MainWindow::setViewportFocused);

    // Visual Studio keeps editor-wide preferences in Tools > Options.
    QMenu* toolsMenu = menuBar()->addMenu(QStringLiteral("&Tools"));
    toolsMenu->addAction(mCommandPaletteAction);
    toolsMenu->addAction(mRunInContextAction);
    toolsMenu->addSeparator();
    toolsMenu->addAction(mRecordProfileAction);
    toolsMenu->addAction(mCaptureFrameAction);
    toolsMenu->addAction(QStringLiteral("Profiling..."), this, [this]() { showToolWindow(mProfilingDock); });
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    toolsMenu->addAction(QStringLiteral("Open saved comparison…"), this, [this]() {
        OpenSavedGraphComparison(*this, {});
    });
#endif
#if LUDUS_TARGET_OS != LUDUS_OS_WEB
    toolsMenu->addSeparator();
    toolsMenu->addAction(QStringLiteral("Localization…"), this, [this]() {
        OpenLocalizationWorkflow(*this,
                                 QFileInfo(Controller_->State().DescriptorPath).absolutePath(),
                                 Controller_->Tooling().PythonPath);
    });
    toolsMenu->addAction(QStringLiteral("UI Settings…"), this, [this]() {
        OpenUiWorkflow(*this, QFileInfo(Controller_->State().DescriptorPath).absolutePath());
    });
    toolsMenu->addAction(QStringLiteral("Character Animation…"), this, [this]() {
        OpenAnimationWorkflow(*this, Controller_->State().DescriptorPath, Controller_->Tooling().ToolingRoot);
    });
    toolsMenu->addSeparator();
    toolsMenu->addAction(QStringLiteral("Biome Definitions…"), this, [this]() {
        OpenBiomeWorkflow(*this, QFileInfo(Controller_->State().DescriptorPath).absolutePath());
    });
    toolsMenu->addAction(QStringLiteral("Environment Recipe Graph…"), this, [this]() {
        OpenEnvironmentGraph(*this, QFileInfo(Controller_->State().DescriptorPath).absolutePath());
    });
    toolsMenu->addAction(QStringLiteral("Wildlife Habitat…"), this, &MainWindow::openWildlifeHabitat);
    toolsMenu->addAction(QStringLiteral("Environment Packs…"), this, [this]() {
        OpenEnvironmentPackWorkflow(*this,
                                    QFileInfo(Controller_->State().DescriptorPath).absolutePath(),
                                    {Renderer_->GetResolvedSdk(), Controller_->Tooling().ToolingRoot});
    });
#endif
    toolsMenu->setObjectName(QStringLiteral("toolsMenu"));
    addWorldDataMenu(*toolsMenu);
    toolsMenu->addSeparator();
    // The Configuration document works without a project, so it stays reachable when the Explorer hides it.
    toolsMenu->addAction(QStringLiteral("&Configuration"), this, [this]() {
        static_cast<void>(mDocuments->OpenDocument(Configuration_));
    });
    toolsMenu->addAction(mOptionsAction);
    connect(mOptionsAction, &QAction::triggered, this, &MainWindow::showOptions);
    connect(mCommandPaletteAction, &QAction::triggered, this, [this]() { showCommandPalette(false); });
    connect(mRunInContextAction, &QAction::triggered, this, [this]() { showCommandPalette(true); });

    QMenu* windowMenu = menuBar()->addMenu(QStringLiteral("&Window"));
    windowMenu->setObjectName(QStringLiteral("windowMenu"));
    buildWindowMenu(windowMenu);

    QMenu* helpMenu = menuBar()->addMenu(QStringLiteral("&Help"));
    AddGuidesAction(*helpMenu, *this);
    helpMenu->addSeparator();
#if LUDUS_TARGET_OS != LUDUS_OS_WEB
    QAction* reportProblem = helpMenu->addAction(QStringLiteral("Report a &Problem..."));
    reportProblem->setObjectName(QStringLiteral("help.reportProblem"));
    connect(reportProblem, &QAction::triggered, this, [this]() { ShowProblemReport(*this); });
#endif
#if defined(LUDUS_EDITOR_CRASH_CAPTURE)
    QAction* crashReporting = helpMenu->addAction(QStringLiteral("Crash &Reporting..."));
    crashReporting->setObjectName(QStringLiteral("help.crashReporting"));
    connect(crashReporting, &QAction::triggered, this, [this]() {
        if (ShowEditorCrashReporting(this) == true)
        {
            mShouldRestart = true;
            close();
        }
    });
#endif
    auto* shortcuts = helpMenu->addAction(QStringLiteral("Keyboard Shortcuts..."));
    shortcuts->setObjectName(QStringLiteral("keyboardShortcutsAction"));
    shortcuts->setShortcut(QKeySequence(Qt::Key_F1));
    connect(shortcuts, &QAction::triggered, this, &MainWindow::ShowShortcuts);
    // Thanks to the Qt Group, QKeySequence documentation, StandardKey:
    // https://doc.qt.io/qt-6/qkeysequence.html. Platform bindings and QAction
    // capability gates apply equally to menus, buttons and shortcuts.
    BuildAction_->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+B")));
    BuildRunAction_->setShortcut(QKeySequence(QStringLiteral("Ctrl+F5")));
    PlayAction_->setShortcut(QKeySequence(Qt::Key_F6));
    StopAction_->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F6));
    connect(WelcomeNewButton_, &QPushButton::clicked, NewProjectAction_, &QAction::trigger);

    connect(OpenAction_, &QAction::triggered, this, &MainWindow::OnOpenRequested);
    connect(SaveAction_, &QAction::triggered, this, &MainWindow::OnSaveRequested);
    connect(ReloadAction_, &QAction::triggered, this, &MainWindow::OnReloadRequested);
    connect(ConfigureAction_, &QAction::triggered, Controller_, &EditorController::Configure);
    connect(BuildAction_, &QAction::triggered, this, [this]() {
        if (Scripts_->ConfirmDiscard())
        {
            Controller_->Build();
        }
    });
    connect(BuildRunAction_, &QAction::triggered, this, [this]() { launchAfterPreview(LaunchAction::Run); });
    connect(StopAction_, &QAction::triggered, this, &MainWindow::stopRun);
    connect(ClearAction_, &QAction::triggered, Controller_, &EditorController::ClearOutput);
    connect(CopyAction_, &QAction::triggered, this, &MainWindow::OnCopyJobDetails);
}

void MainWindow::launchAfterPreview(LaunchAction action,
                                    const QString& debugger,
                                    bool shouldSetUpDebugger,
                                    const QString& hostedWindowAddress,
                                    const ToolLaunch& worldLaunch)
{
    if (AudioLaunchPending_ || AudioClosing_ ||
        (action != LaunchAction::BuiltInWorld &&
         (Scripts_->ConfirmDiscard() == false || World_->ConfirmDiscard() == false ||
          Renderer_->ConfirmDiscard() == false)))
    {
        World_->EndPlayInViewport();
        if (action == LaunchAction::BuiltInWorld)
        {
            showPlayStage(PlayProgressStage::Hidden);
        }
        return;
    }
    mIsPlayRunInViewport = hostedWindowAddress.isEmpty() == false;
    if (mIsPlayRunInViewport == false)
    {
        // A non-hosted session needs the World viewport to release device admission.
        // A viewport still resuming from the previous session resumes after this one too.
        ResumeViewport_ = World_->IsPreviewRunningOrStarting();
        ResumeViewportEpoch_ = Controller_->State().ProjectEpoch;
        // A World scene that waits for the viewport's first frame keeps its candidate until the game exits.
        World_->PausePreview();
        World_->SetPlayingElsewhere(true);
        mIsRunElsewhere = true;
    }
    AudioLaunchPending_ = true;
    Audio_->setEnabled(false);
    Audio_->ShutdownPreview();
    RenderCapabilities();
    const auto epoch = Controller_->State().ProjectEpoch;
    const auto digest = Controller_->State().SavedDigest;
    // Stop or Cancel while audio shuts down retires the launch before its job exists.
    const uint64 playGeneration = mPlayWaitGeneration;
    auto* timer = new QTimer(this);
    timer->setInterval(20);
    connect(timer,
            &QTimer::timeout,
            this,
            [this,
             timer,
             epoch,
             digest,
             playGeneration,
             action,
             debugger,
             shouldSetUpDebugger,
             hostedWindowAddress,
             worldLaunch]() {
                if (Audio_->PreviewFinished() == false)
                {
                    return;
                }
                timer->stop();
                timer->deleteLater();
                AudioLaunchPending_ = false;
                if (AudioClosing_)
                {
                    return;
                }
                Audio_->ResetPreview();
                Audio_->setEnabled(Controller_->State().Document == DocumentState::ProjectLoaded);
                RenderCapabilities();
                const bool isCancelled = playGeneration != mPlayWaitGeneration;
                if (isCancelled == true || epoch != Controller_->State().ProjectEpoch ||
                    digest != Controller_->State().SavedDigest)
                {
                    World_->EndPlayInViewport();
                    mIsPlayRunInViewport = false;
                    World_->SetPlayingElsewhere(false);
                    mIsRunElsewhere = false;
                    if (action == LaunchAction::BuiltInWorld && isCancelled == false)
                    {
                        showPlayStage(PlayProgressStage::Hidden);
                    }
                    if (worldLaunch.CaptureNextFrameDirectory.isEmpty() == false)
                    {
                        endStandaloneCapture(QStringLiteral("Play stopped before the World started, so nothing was "
                                                            "captured. Capture again."));
                    }
                    if (isCancelled == true && ResumeViewport_ == true && CloseConfirmed_ == false &&
                        ResumeViewportEpoch_ == Controller_->State().ProjectEpoch)
                    {
                        // Nothing launched: the paused World viewport shows the editor view again.
                        ResumeViewport_ = false;
                        World_->ResumePreview();
                    }
                    return;
                }
                switch (action)
                {
                    case LaunchAction::Run:
#if defined(Q_OS_MACOS)
                        Controller_->BuildRun(hostedWindowAddress, true);
                        break;
#endif
                    case LaunchAction::RunWithoutWindow:
                        Controller_->BuildRun(hostedWindowAddress);
                        break;
                    case LaunchAction::BuiltInWorld:
                        Controller_->PlayWorld(worldLaunch);
                        // A refused job leaves nothing to follow; a started one reports its first stage.
                        renderPlayProgress();
                        if (worldLaunch.CaptureNextFrameDirectory.isEmpty() == false)
                        {
                            if (Controller_->State().ActiveJob != 0 &&
                                Controller_->State().ActiveAction == ActionKind::PlayWorld)
                            {
                                mStandaloneCaptureDirectory.clear();
                                mStandaloneCaptureJob = Controller_->State().ActiveJob;
                                mProfilingPanel->GetCapturePanel().GetController().BeginStandaloneLaunch();
                            }
                            else
                            {
                                endStandaloneCapture(
                                    QStringLiteral("Play did not start the World: %1").arg(StatusLabel_->text()));
                            }
                        }
                        break;
                    case LaunchAction::Play:
                        Controller_->Play();
                        break;
                    case LaunchAction::Debug:
                        Controller_->BuildDebug(debugger, shouldSetUpDebugger);
                        break;
                }
            });
    timer->start();
}

void MainWindow::stopRun()
{
    // Stop also retires a project Play still waiting for its World save, viewport, spawn check or audio shutdown,
    // plus any Play With Latest Edits replacement preparation.
    ++mPlayWaitGeneration;
    mIsPlayTransitioning = false;
    mPromotedPlay = {};
    cancelPlayReplacement();
    if (mPlayProgressOrNull->GetStage() != PlayProgressStage::Hidden &&
        Controller_->State().OperationPhase == Phase::Idle)
    {
        // No job exists yet, so nothing was launched or written by Play. A launch still waiting for audio rolls the
        // viewport back when its wait ends.
        mIsPlayUnsaved = false;
        mPlayReplacementNote.clear();
        showPlayStage(PlayProgressStage::Hidden);
        StatusLabel_->setText(QStringLiteral("Play cancelled before the game started. The saved World, the editor "
                                             "camera and the selection are unchanged."));
        return;
    }
    stopActivePlaySession();
}

void MainWindow::stopActivePlaySession()
{
    if (mIsPlayRunInViewport == false || World_->IsPlayingInViewport() == false ||
        Controller_->State().OperationPhase != Phase::Running)
    {
        Controller_->Stop();
        return;
    }
    // Stop closes the game's window like its own close button; the supervisor's stop is the backstop. The backstop
    // stops only this Play's job: a Play started after this one ended within the grace period keeps running.
    World_->RequestPlayClose();
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    const foundation::uint64 job = Controller_->State().ActiveJob;
    QTimer::singleShot(PLAY_CLOSE_GRACE_MILLISECONDS, this, [this, epoch, job]() {
        if (Controller_->State().ProjectEpoch == epoch && Controller_->State().ActiveJob == job &&
            Controller_->State().OperationPhase == Phase::Running)
        {
            Controller_->Stop();
        }
    });
}

ProjectDescriptor MainWindow::DraftFromFields() const
{
    ProjectDescriptor draft = Controller_->State().Draft;
    draft.Name = NameEdit_->text();
    draft.ProviderKind = ProviderBox_->currentText() == QStringLiteral("cmake") ? Provider::Cmake : Provider::Ludus;
    draft.SourceDir = SourceDirEdit_->text();
    draft.Preset = PresetBox_->currentData().toString();
    draft.Target = TargetBox_->currentText();
    draft.RunCwd = CwdEdit_->text();
    draft.RunArgs.clear();
    for (int i = 0; i < ArgsList_->count(); ++i)
    {
        draft.RunArgs.append(ArgsList_->item(i)->text());
    }
    return draft;
}

void MainWindow::OnFieldEdited()
{
    if (Rendering_)
    {
        return; // field change came from RenderFields, not a user edit
    }
    // Rendering blocks edit signals. Accept this input synchronously so Save or
    // a project switch cannot overtake a queued field edit.
    const ProjectDescriptor draft = DraftFromFields();
    auto* field = sender();
    Controller_->EditDraft(draft, field != nullptr && field == LastEditedField_);
    LastEditedField_ = field;
}

void MainWindow::OnAddArgument()
{
    if (Rendering_)
    {
        return;
    }
    auto* item = new QListWidgetItem(QString(), ArgsList_);
    item->setFlags(item->flags() | Qt::ItemIsEditable);
    ArgsList_->editItem(item);
    OnFieldEdited();
}

void MainWindow::OnRemoveArgument()
{
    if (Rendering_)
    {
        return;
    }
    delete ArgsList_->takeItem(ArgsList_->currentRow());
    OnFieldEdited();
}

void MainWindow::OnOpenRequested()
{
    if (Controller_->Caps().CanOpen == false)
    {
        return;
    }
    const QString directory = Controller_->State().DescriptorPath.isEmpty()
                                  ? QString()
                                  : QFileInfo(Controller_->State().DescriptorPath).absolutePath();
    const auto epoch = Controller_->State().ProjectEpoch;
    OpenEditorDocument(this,
                       {
                           .Title = QStringLiteral("Open Project Folder"),
                           .Directory = directory,
                           .Filter = QStringLiteral("Ludus Project (*.json)"),
                           .ProjectFolder = true,
                       },
                       [this, epoch](const QString& path) {
                           if (Controller_->State().ProjectEpoch == epoch)
                           {
                               OpenProjectPath(path);
                           }
                       });
}

void MainWindow::OpenProjectPath(const QString& path)
{
    if (path.isEmpty() || Controller_->Caps().CanOpen == false || Content_->Importing() || AudioClosing_ ||
        (Audio_->ConfirmDiscard() == false || Scripts_->ConfirmDiscard() == false ||
         World_->ConfirmDiscard() == false || Renderer_->ConfirmDiscard() == false) ||
        mCodeArea->ConfirmDiscardAll() == false)
    {
        return;
    }
    Audio_->StopPreview();
    if (ConfirmProjectChange(QStringLiteral("opening another project")) == false ||
        Configuration_->ConfirmProjectSwitch(path) == false)
    {
        return;
    }
    Controller_->OpenProject(path);
}

void MainWindow::OnSaveRequested()
{
    QWidget* areaOrNull = getActiveWorkspaceOrNull();
    if (areaOrNull == World_)
    {
        (void)World_->Save();
        // A saved World may be new; keep Project Explorer's snapshot current.
        mProjectExplorer->Refresh();
        return;
    }
    if (areaOrNull == Scripts_)
    {
        (void)Scripts_->Save();
        return;
    }
    if (areaOrNull == Renderer_)
    {
        static_cast<void>(Renderer_->Save());
        mProjectExplorer->Refresh();
        return;
    }
    if (areaOrNull == Configuration_)
    {
        Configuration_->Save();
        return;
    }
    if (areaOrNull == mCodeArea)
    {
        CodeDocumentTab* tabOrNull = mCodeArea->GetActiveTabOrNull();
        if (tabOrNull != nullptr && tabOrNull->GetSessionKey().isEmpty() == false)
        {
            if (tabOrNull->IsReadOnly() == false)
            {
                const bool isSaved = Renderer_->Save();
                tabOrNull->GetBanner().ShowExplanation(isSaved == true ? QString() : Renderer_->GetStatusText());
                if (isSaved == true)
                {
                    mProjectExplorer->Refresh();
                }
            }
        }
        else
        {
            static_cast<void>(mCodeArea->SaveActiveTab());
        }
        return;
    }
    if (areaOrNull != nullptr && areaOrNull->isAncestorOf(Audio_))
    {
        if (Audio_->CanSave())
        {
            Audio_->Save();
        }
        return;
    }
    if (areaOrNull == ProjectSettings_)
    {
        (void)SaveProjectSettings();
    }
}

bool MainWindow::SaveProjectSettings()
{
    CommitProjectFields();
    const auto& state = Controller_->State();
    if (Content_->Importing() && state.Draft.SourceDir != state.Saved.SourceDir)
    {
        StatusLabel_->setText(QStringLiteral("Finish or cancel content work before saving a changed source root."));
        return false;
    }
    if (state.Draft.SourceDir != state.Saved.SourceDir &&
        (Audio_->ConfirmDiscard() == false || Scripts_->ConfirmDiscard() == false ||
         World_->ConfirmDiscard() == false || Renderer_->ConfirmDiscard() == false))
    {
        return false;
    }
    if (state.Draft.SourceDir == state.Saved.SourceDir && Renderer_->IsDirty() == true && Renderer_->Save() == false)
    {
        StatusLabel_->setText(QStringLiteral("The renderer could not be saved. Resolution edits remain in its draft."));
        return false;
    }
    // Bindings save through the project tools, which validate the whole draft first. A failure stays in the
    // Render graph bindings section with its field and repair; the descriptor still saves.
    if (mGraphBindingsOrNull->IsDirty() == true && mGraphBindingsOrNull->GetDraft().IsPresent == true)
    {
        static_cast<void>(mGraphBindingsOrNull->Save());
    }
    if (saveWorldData() == false)
    {
        StatusLabel_->setText(QStringLiteral("The World Data was not saved. Its edits remain in the draft."));
        return false;
    }
    const ResultCode result = Controller_->Save();
    if (result == ResultCode::Conflict)
    {
        const foundation::uint64 epoch = state.ProjectEpoch;
        const foundation::uint64 revision = Controller_->ProjectRevision();
        const LoadOutcome disk = Controller_->Store().Load(state.DescriptorPath);
        if (ConfirmProjectConflictReload(*this, state.DescriptorPath, state.Saved, disk, state.Draft) == true &&
            state.ProjectEpoch == epoch && Controller_->ProjectRevision() == revision)
        {
            reloadProject(true);
        }
        return false;
    }
#if defined(Q_OS_WASM)
    if (Controller_->State().Dirty() == false)
    {
        return downloadBrowserProject();
    }
#endif
    return Controller_->State().Dirty() == false;
}

void MainWindow::OnReloadRequested()
{
    reloadProject(false);
}

void MainWindow::reloadProject(bool hasConfirmedProjectDiscard)
{
    if (Content_->Importing())
    {
        return;
    }
    CommitProjectFields();
    if (Audio_->ConfirmDiscard() == false || Scripts_->ConfirmDiscard() == false || World_->ConfirmDiscard() == false ||
        Renderer_->ConfirmDiscard() == false || mCodeArea->ConfirmDiscardAll() == false ||
        Configuration_->ConfirmProjectSwitch(Controller_->State().DescriptorPath) == false)
    {
        return;
    }
    Audio_->StopPreview();
    if (hasConfirmedProjectDiscard == false && Controller_->State().Dirty() == true)
    {
        const auto choice = QMessageBox::question(this,
                                                  QStringLiteral("Unsaved changes"),
                                                  QStringLiteral("Discard changes and reload from disk?"),
                                                  QMessageBox::Discard | QMessageBox::Cancel);
        if (choice != QMessageBox::Discard)
        {
            return;
        }
    }
    if (Controller_->Reload() == false && hasConfirmedProjectDiscard == true)
    {
        const QString detail = Controller_->State().Result.Message.toHtmlEscaped();
        QMessageBox::warning(
            this,
            QStringLiteral("Project reload failed"),
            QStringLiteral("<p>Your draft and undo history are still available.</p>"
                           "<p>%1</p><p>Repair or restore the descriptor on disk, then retry Reload.</p>")
                .arg(detail));
    }
}

void MainWindow::OnCopyJobDetails()
{
    QApplication::clipboard()->setText(Controller_->JobDetails());
}

void MainWindow::OnStateChanged()
{
    LUDUS_PROFILE_SCOPE(EditorStateChanged);
    if (RenderedProjectEpoch_ != Controller_->State().ProjectEpoch)
    {
        mDocuments->ClearClosedDocumentHistory();
#if !defined(Q_OS_WASM)
        // Starting Play advances the epoch without changing projects. Keep unsaved preferences.
        if (Controller_->PlayState().Phase != PlayPhase::Starting)
        {
            const ToolingPaths& tooling = Controller_->Tooling();
            Configuration_->SetProject(Controller_->State().DescriptorPath, tooling.PythonPath, tooling.ToolingRoot);
        }
#endif
    }
    mProfilingPanel->SetProjectRoot(QFileInfo(Controller_->State().DescriptorPath).absolutePath());
#if !defined(Q_OS_WASM)
    renderRenderCallbacks();
#endif
    RenderFields();
    RenderRecentProjects();
    RenderCapabilities();
    RenderStatus();
    const auto& state = Controller_->State();
    const bool loaded = state.Document == DocumentState::ProjectLoaded;
    const bool isEnteringWelcome = loaded == false && mDocuments->IsDocumentAvailable(Welcome_) == false;
    const bool isEnteringProject = loaded && mDocuments->IsDocumentAvailable(Welcome_);
    if (isEnteringWelcome == true)
    {
        // Capture the project's dock sizes and documents before Welcome replaces them.
        SetProjectWorkspace({}, false);
        mShouldRestoreWorldLists = mWorldListsDock->isHidden() == false;
        mWorldListsDock->hide();
    }
    // Configuration also supports offline previews when no project is open.
    for (QWidget* document : mDocuments->GetDocuments())
    {
        mDocuments->SetDocumentAvailable(document,
                                         document == Welcome_ ? loaded == false
                                                              : loaded == true || document == Configuration_);
    }
    if (isEnteringWelcome)
    {
        static_cast<void>(mDocuments->OpenDocument(Welcome_));
    }
    else if (isEnteringProject)
    {
        // A project opens on its World, like a solution opening on its startup document, with
        // Project Settings (setup status and build commands) as a background tab. A saved
        // per-project arrangement may replace this below.
        if (mShouldRestoreWorldLists == true)
        {
            mShouldRestoreWorldLists = false;
            mWorldListsDock->show();
        }
        static_cast<void>(mDocuments->OpenDocument(ProjectSettings_));
        static_cast<void>(mDocuments->OpenDocument(World_));
        World_->setFocus();
    }
    renderEmptyStates();
    Audio_->setEnabled(state.Document == DocumentState::ProjectLoaded && AudioClosing_ == false &&
                       AudioLaunchPending_ == false);
    if (state.Document == DocumentState::ProjectLoaded)
    {
        const auto root = QDir(QFileInfo(state.DescriptorPath).absolutePath()).absoluteFilePath(state.Saved.SourceDir);
        const bool restore =
            QFileInfo(root).canonicalFilePath() != ProjectLayoutRoot_ || state.ProjectEpoch != ProjectLayoutEpoch_;
        if (restore && QFileInfo(root).canonicalFilePath() == ProjectLayoutRoot_)
        {
            SaveProjectWorkspace();
        }
        ProjectLayoutEpoch_ = state.ProjectEpoch;
        SetProjectWorkspace(root, false);
        World_->SetProject(root, state.ProjectEpoch);
        Renderer_->SetProject(QFileInfo(state.DescriptorPath).absolutePath(), state.ProjectEpoch);
        mShaderFormatting->SetProjectRoot(QFileInfo(state.DescriptorPath).absolutePath());
        // A new epoch drops the previous project's code hosts; a reload reopens
        // them fresh, so no view keeps editing a stale document identity. Binding
        // recovery here reads the project's crash journal before tabs restore.
        mCodeArea->SetProject(root, state.ProjectEpoch);
        mCodeArea->SetNativeProject(root, state.DescriptorPath, state.Saved.Preset);
        if (mSearchScopeOrNull != nullptr)
        {
            mSearchScopeOrNull->SetProjectRoot(root);
        }
        if (restore)
        {
            // The bindings file sits beside ludus.project.json; a reload restarts its draft from disk.
            mGraphBindingsOrNull->SetProject(
                QFileInfo(QFileInfo(state.DescriptorPath).absolutePath()).canonicalFilePath());
            mWorldDataOrNull->SetProject(QFileInfo(QFileInfo(state.DescriptorPath).absolutePath()).canonicalFilePath());
            SetProjectWorkspace(root, true);
            // After the saved tab layout is restored, reopen any unsaved buffer
            // the journal held and re-anchor its draft to the current baseline.
            mCodeArea->RestoreRecoveredBuffers();
        }
        Scripts_->SetProject(QFileInfo(state.DescriptorPath).absolutePath(), root, state.Saved.Preset);
        if (restore == true)
        {
            // A new project identity retires the previous project's render-graph rows.
            mErrorList->ReplaceEntries(ErrorListProducer::RenderGraph, {});
            mProjectExplorer->SetProject(root, state.Saved.Name);
        }
        Audio_->SetRoot(QDir(root).absoluteFilePath(QStringLiteral("content")));
        // The browser lists the audio catalog under content/ and the cooked scene assets under assets/.
        Content_->SetProject(QDir(root).absoluteFilePath(QStringLiteral("content")), state.ProjectEpoch, root);
        mWorldReferences->SetProjectRoot(root);
    }

    else
    {
        SetProjectWorkspace({}, false);
        mGraphBindingsOrNull->SetProject({});
        mWorldDataOrNull->SetProject({});
        World_->SetProject({}, state.ProjectEpoch);
        Scripts_->SetProject({}, {}, {});
        Renderer_->SetProject({}, state.ProjectEpoch);
        mShaderFormatting->SetProjectRoot({});
        // Closing the project flushes a final recovery checkpoint, then retires
        // its code hosts and tabs and unbinds the journal (empty project root).
        mCodeArea->FlushRecovery();
        mCodeArea->SetProject({}, state.ProjectEpoch);
        mCodeArea->SetNativeProject({}, {}, {});
        if (mSearchScopeOrNull != nullptr)
        {
            mSearchScopeOrNull->SetProjectRoot({});
        }
        mErrorList->ReplaceEntries(ErrorListProducer::RenderGraph, {});
        if (isEnteringWelcome == true)
        {
            mProjectExplorer->SetProject({}, {});
        }
        Audio_->SetRoot(QString());
        Content_->SetProject(QString(), state.ProjectEpoch);
        mWorldReferences->SetProjectRoot(QString());
    }

    if (mIsPlayRunInViewport == true && state.OperationPhase == Phase::Idle && AudioLaunchPending_ == false)
    {
        // The game exited, crashed, was stopped or never launched: the viewport edits again.
        mIsPlayRunInViewport = false;
        World_->EndPlayInViewport();
    }
    if (mIsRunElsewhere == true && state.OperationPhase == Phase::Idle && AudioLaunchPending_ == false)
    {
        // The session ended or never started. Clear the pause status before resuming the viewport.
        mIsRunElsewhere = false;
        World_->SetPlayingElsewhere(false);
    }
    if (ResumeViewport_ && state.OperationPhase == Phase::Idle && AudioLaunchPending_ == false)
    {
        ResumeViewport_ = false;
        if (CloseConfirmed_ == false && loaded && state.ProjectEpoch == ResumeViewportEpoch_)
        {
            World_->ResumePreview();
        }
    }
    renderPlayProgress();
    // If a close was requested and the workspace is now closeable, finish.
    RenderProperties();
    Timing_->Render();
    // Timing is closed by default; the first play session of this editor run opens it, and closing it
    // afterwards stays closed until Reset Window Layout.
    const PlayPhase playPhase = Controller_->PlayState().Phase;
    const bool isPlaySessionActive = playPhase == PlayPhase::Running || playPhase == PlayPhase::Paused;
    if (isPlaySessionActive == true && mWasPlaySessionActive == false && mHasTimingOpenedForPlay == false &&
        mIsViewportFocused == false)
    {
        mHasTimingOpenedForPlay = true;
        openToolWindow(TimingDock_);
    }
    mWasPlaySessionActive = isPlaySessionActive;
    renderGraphCommands();
    renderDocumentTitles();
    if (CloseConfirmed_ && Controller_->Caps().CanCloseImmediately)
    {
        close();
    }
}

void MainWindow::RenderRecentProjects()
{
    const QList<RecentProject>& projects = Controller_->RecentProjects();
    QStringList stamp;
    QSet<QString> missingPaths;
    for (const RecentProject& project : projects)
    {
        stamp.append(project.Name);
        stamp.append(project.DescriptorPath);
        const bool isMissing = QFileInfo(project.DescriptorPath).isFile() == false;
        if (isMissing == true)
        {
            missingPaths.insert(project.DescriptorPath);
        }
        stamp.append(isMissing == true ? QStringLiteral("Missing") : QString());
    }
    StateViewContent recentEmpty;
    recentEmpty.Icon = EditorIcon::OpenProject;
    recentEmpty.Message = QStringLiteral("No recent projects yet.");
    recentEmpty.ShortcutHint = QStringLiteral("Open a project (%1) to add it here.")
                                   .arg(OpenAction_->shortcut().toString(QKeySequence::NativeText));
    mRecentEmptyStateOrNull->SetContent(recentEmpty);
    mRecentEmptyStateOrNull->setVisible(projects.isEmpty());
    RecentList_->setVisible(projects.isEmpty() == false);
    RecentOpenButton_->setVisible(projects.isEmpty() == false);
    mRecentRemoveButtonOrNull->setVisible(projects.isEmpty() == false);
    if (stamp == RecentProjectsStamp_)
    {
        return;
    }
    RecentProjectsStamp_ = stamp;
    const auto* selected = RecentList_->currentItem();
    const QString selectedPath = selected != nullptr ? selected->data(Qt::UserRole).toString() : QString();
    const QSignalBlocker blocker(RecentList_);
    RecentList_->clear();
    RecentMenu_->clear();
    // Projects that can open come first; missing ones follow in their own quieter section, so a stale entry never
    // pushes a working project down the list. The File menu keeps the plain most-recent order.
    QList<RecentProject> listed;
    QList<RecentProject> missing;
    for (const RecentProject& project : projects)
    {
        (missingPaths.contains(project.DescriptorPath) == true ? missing : listed).append(project);
    }
    const qsizetype missingStart = listed.size();
    listed.append(missing);
    // Worktrees of one game share its name; each such row also names the folder that tells it apart.
    QStringList listedNames;
    QStringList listedPaths;
    for (const RecentProject& project : std::as_const(listed))
    {
        listedNames.append(project.Name);
        listedPaths.append(project.DescriptorPath);
    }
    const QStringList qualifiers = GetRecentProjectQualifiers(listedNames, listedPaths);
    for (qsizetype row = 0; row < listed.size(); ++row)
    {
        const RecentProject& project = listed.at(row);
        const bool isMissing = row >= missingStart;
        if (row == missingStart)
        {
            // One quiet row opens and closes every missing project below it.
            QListWidgetItem* group =
                new QListWidgetItem(GetMissingRecentProjectsGroupLabel(missing.size()), RecentList_);
            group->setData(RECENT_PROJECT_IS_MISSING_GROUP_ROLE, true);
        }
        const QString qualified = qualifiers.at(row).isEmpty() == true
                                      ? project.Name
                                      : project.Name + GetDocumentQualifierSeparator() + qualifiers.at(row);
        const QString name = isMissing ? QStringLiteral("%1 (missing)").arg(qualified) : qualified;
        // The text is what assistive technology reads; RecentProjectDelegate draws the name and path from the roles.
        auto* item = new QListWidgetItem(name + QStringLiteral("\n") + project.DescriptorPath, RecentList_);
        item->setIcon(windowIcon());
        item->setData(Qt::UserRole, project.DescriptorPath);
        item->setData(RECENT_PROJECT_NAME_ROLE, project.Name);
        item->setData(RECENT_PROJECT_QUALIFIER_ROLE, qualifiers.at(row));
        item->setData(RECENT_PROJECT_IS_MISSING_ROLE, isMissing);
        item->setToolTip(isMissing ? QStringLiteral("%1\nThis project's file is missing. Remove it from the list.")
                                         .arg(project.DescriptorPath)
                                   : project.DescriptorPath);
        if (isMissing == true)
        {
            // Dimmed like a disabled control so an entry that cannot open reads as unavailable.
            item->setForeground(palette().color(QPalette::Disabled, QPalette::Text));
        }
        if (project.DescriptorPath == selectedPath)
        {
            RecentList_->setCurrentItem(item);
        }
    }
    for (const RecentProject& project : projects)
    {
        const bool isMissing = missingPaths.contains(project.DescriptorPath);
        const QString name = isMissing ? QStringLiteral("%1 (missing)").arg(project.Name) : project.Name;
        // Escape ampersands so project names/paths are literal menu labels.
        QString label = name + QStringLiteral(" — ") + project.DescriptorPath;
        label.replace(QStringLiteral("&"), QStringLiteral("&&"));
        auto* action = RecentMenu_->addAction(windowIcon(), label);
        action->setData(project.DescriptorPath);
        action->setToolTip(project.DescriptorPath);
        connect(action, &QAction::triggered, this, [this, path = project.DescriptorPath]() {
            QTimer::singleShot(0, this, [this, path]() { OpenProjectPath(path); });
        });
    }
    mRecentRemoveMissingButtonOrNull->setText(QStringLiteral("Remove Missing (%1)").arg(missing.size()));
    mRecentRemoveMissingButtonOrNull->setVisible(missing.isEmpty() == false);
    setMissingRecentProjectsOpen(mIsMissingRecentProjectsOpen);
    if (RecentList_->currentItem() == nullptr && RecentList_->count() != 0)
    {
        RecentList_->setCurrentRow(0);
    }
    RecentOpenButton_->setEnabled(Controller_->Caps().CanOpen && hasSelectedRecentProject());
    mRecentRemoveButtonOrNull->setEnabled(Controller_->Caps().CanOpen && hasSelectedRecentProject());
    mRecentRemoveMissingButtonOrNull->setEnabled(Controller_->Caps().CanOpen);
}

bool MainWindow::hasSelectedRecentProject() const
{
    const QListWidgetItem* itemOrNull = RecentList_->currentItem();
    return itemOrNull != nullptr && itemOrNull->data(RECENT_PROJECT_IS_MISSING_GROUP_ROLE).toBool() == false;
}

void MainWindow::setMissingRecentProjectsOpen(bool isOpen)
{
    mIsMissingRecentProjectsOpen = isOpen;
    QListWidgetItem* groupOrNull = nullptr;
    for (int row = 0; row < RecentList_->count(); ++row)
    {
        QListWidgetItem* item = RecentList_->item(row);
        if (item->data(RECENT_PROJECT_IS_MISSING_GROUP_ROLE).toBool() == true)
        {
            groupOrNull = item;
        }
        else if (item->data(RECENT_PROJECT_IS_MISSING_ROLE).toBool() == true)
        {
            item->setHidden(isOpen == false);
        }
    }
    if (groupOrNull == nullptr)
    {
        return;
    }
    groupOrNull->setData(RECENT_PROJECT_IS_MISSING_GROUP_OPEN_ROLE, isOpen);
    groupOrNull->setToolTip(GetMissingRecentProjectsGroupToolTip(isOpen));
    // A hidden project cannot stay current: the group row that hid it takes its place.
    const QListWidgetItem* currentOrNull = RecentList_->currentItem();
    if (currentOrNull != nullptr && currentOrNull->isHidden() == true)
    {
        const QSignalBlocker blocker(RecentList_);
        RecentList_->setCurrentItem(groupOrNull);
    }
    RecentOpenButton_->setEnabled(Controller_->Caps().CanOpen && hasSelectedRecentProject());
    mRecentRemoveButtonOrNull->setEnabled(Controller_->Caps().CanOpen && hasSelectedRecentProject());
}

void MainWindow::RenderFields()
{
    Rendering_ = true;
    const QSignalBlocker b1(NameEdit_);
    const QSignalBlocker b2(ProviderBox_);
    const QSignalBlocker b3(SourceDirEdit_);
    const QSignalBlocker b4(PresetBox_);
    const QSignalBlocker b5(TargetBox_);
    const QSignalBlocker b6(CwdEdit_);
    const QSignalBlocker b7(ArgsList_);

    const ProjectDescriptor& draft = Controller_->State().Draft;
    const bool identityChanged = RenderedProjectEpoch_ != Controller_->State().ProjectEpoch;
    RenderedProjectEpoch_ = Controller_->State().ProjectEpoch;
    // Qt's setText clears selection and text Undo. Only replace content when
    // the document changed; ordinary state notifications preserve edit buffers.
    // Thanks to Qt Group, QLineEdit, text property/Undo documentation:
    // https://doc.qt.io/qt-6/qlineedit.html#text-prop
    const auto text = [identityChanged](QLineEdit* edit, const QString& value) {
        if (identityChanged || edit->text() != value)
        {
            edit->setText(value);
        }
    };
    text(NameEdit_, draft.Name);
    text(SourceDirEdit_, draft.SourceDir);
    text(CwdEdit_, draft.RunCwd);
    const auto provider = draft.ProviderKind == Provider::Cmake ? QStringLiteral("cmake") : QStringLiteral("ludus");
    if (ProviderBox_->currentText() != provider)
    {
        ProviderBox_->setCurrentText(provider);
    }
    auto* profiles = static_cast<QStandardItemModel*>(PresetBox_->model());
    for (foundation::int32 index = 0; index < PresetBox_->count(); ++index)
    {
        const auto preset = PresetBox_->itemData(index).toString();
        const bool supported = draft.Version == 2 || preset == QStringLiteral("linux-clang-debug") ||
                               preset == QStringLiteral("linux-clang-development");
        profiles->item(index)->setEnabled(supported);
    }
    if (PresetBox_->currentData().toString() != draft.Preset)
    {
        PresetBox_->setCurrentIndex(PresetBox_->findData(draft.Preset));
    }

    // Executable-only dropdown after Configure; the current (possibly invalid)
    // target stays visible until corrected.
    const QStringList& discovered = Controller_->State().DiscoveredTargets;
    const QString current = draft.Target;
    if (identityChanged || (RenderedTargets_ != discovered && TargetBox_->lineEdit()->hasFocus() == false))
    {
        TargetBox_->clear();
        TargetBox_->addItems(discovered);
        RenderedTargets_ = discovered;
    }
    text(TargetBox_->lineEdit(), current);

    QStringList displayedArgs;
    for (foundation::int32 index = 0; index < ArgsList_->count(); ++index)
    {
        displayedArgs.append(ArgsList_->item(index)->text());
    }
    if (identityChanged || displayedArgs != draft.RunArgs)
    {
        const auto selected = ArgsList_->currentRow();
        ArgsList_->clear();
        for (const QString& arg : draft.RunArgs)
        {
            auto* item = new QListWidgetItem(arg, ArgsList_);
            item->setFlags(item->flags() | Qt::ItemIsEditable);
        }
        if (identityChanged == false && selected >= 0 && selected < ArgsList_->count())
        {
            ArgsList_->setCurrentRow(selected);
        }
    }

    // Render output and runtime status.
    const auto output = Controller_->Log().Text();
    if (Output_->toPlainText() != output)
    {
        Output_->setPlainText(output);
        mBuildErrorsTimer.start();
    }
    Rendering_ = false;
}

void MainWindow::RenderCapabilities()
{
    const Capabilities caps = Controller_->Caps();
#if defined(Q_OS_WASM)
    PlayAction_->setEnabled(Controller_->CanPlay() && AudioLaunchPending_ == false);
    mPlayOnDeviceAction->setEnabled(false);
    mPlayOnDeviceRepeatAction->setEnabled(false);
#else
    // A custom GameHost game keeps Live Play; every other project plays its Starting World (macOS Metal only).
    const bool isCustomGame = hasCustomGamePlay() == true;
    const bool canPlayBuiltIn = canPlayBuiltInWorld() == true && AudioLaunchPending_ == false;
    PlayAction_->setEnabled(isCustomGame == true ? Controller_->CanPlay() && AudioLaunchPending_ == false
                                                 : canPlayBuiltIn == true);
    if (isCustomGame == true || canPlayBuiltInWorld() == false)
    {
        PlayAction_->setText(QStringLiteral("Build and Start &Live Play"));
        PlayAction_->setIconText(QStringLiteral("Live Play"));
        PlayAction_->setToolTip(mLivePlayToolTip);
    }
    else
    {
        PlayAction_->setText(QStringLiteral("&Play"));
        PlayAction_->setIconText(QStringLiteral("Play"));
        PlayAction_->setToolTip(QStringLiteral("Play the project's Starting World with the built-in first-person "
                                               "player. The first Play asks where the player starts."));
    }
    mPlaySettingsAction->setEnabled(Controller_->State().Document == DocumentState::ProjectLoaded &&
                                    isCustomGame == false);
    // The open World's own problems (unsaved, no spawn selected) are reported when it is chosen.
    mPlaySelectedSpawnAction->setEnabled(canPlayBuiltIn == true && isCustomGame == false);
    const bool hasProject = Controller_->State().Document == DocumentState::ProjectLoaded;
    mPlayOnDeviceAction->setEnabled(hasProject == true);
    mPlayOnDeviceRepeatAction->setEnabled(hasProject == true &&
                                          HasCompletePlayOnDeviceSetup(ReadPlayOnDeviceSettings(QSettings())) == true);
#endif
    BuildReloadAction_->setEnabled(Controller_->CanBuildReload());
    const auto play = Controller_->PlayState().Phase;
    const bool debuggerStopped = Controller_->PlayState().DebuggerStopped;
    AutoReloadAction_->setEnabled(play == PlayPhase::Running || play == PlayPhase::Paused);
    ReloadAssetAction_->setEnabled(debuggerStopped == false &&
                                   (play == PlayPhase::Running || play == PlayPhase::Paused));
    {
        const QSignalBlocker blocker(AutoReloadAction_);
        AutoReloadAction_->setChecked(Controller_->AutoReloadEnabled());
    }
    const bool isSessionLive = play == PlayPhase::Running || play == PlayPhase::Paused;
    for (QAction* action : {StepAction_, BuildReloadAction_})
    {
        action->setVisible(isSessionLive);
    }
    // Pause and Resume take turns in one place of the Play group, so the row never moves: Pause shows, disabled
    // until a Live Play session runs, and Resume takes its place while the session is paused.
    PauseAction_->setVisible(play != PlayPhase::Paused);
    ResumeAction_->setVisible(play == PlayPhase::Paused);
    // Focus Viewport hides every toolbar; leaving it restores the session toolbar with the rest.
    if (mIsViewportFocused == false && mSessionToolbar->isHidden() == isSessionLive)
    {
        mSessionToolbar->setVisible(isSessionLive);
    }
    PauseAction_->setEnabled(debuggerStopped == false && play == PlayPhase::Running);
    const bool isPausedInScript = Controller_->PlayState().IsPausedInScript();
    const QString scriptPauseReason =
        QStringLiteral("A script is stopped inside this paused tick. Continue or step it in Scripts first, or Stop.");
    ResumeAction_->setEnabled(Controller_->CanAdvancePausedPlay());
    ResumeAction_->setToolTip(isPausedInScript == true ? scriptPauseReason
                                                       : QStringLiteral("Resume the paused Live Play session."));
    StepAction_->setEnabled(Controller_->CanAdvancePausedPlay());
    StepAction_->setToolTip(isPausedInScript == true
                                ? scriptPauseReason
                                : QStringLiteral("Advance the paused Live Play session by one step."));
    RefreshPropertiesAction_->setEnabled(play == PlayPhase::Running || play == PlayPhase::Paused);
    ApplySessionButton_->setEnabled(Controller_->CanEditProperties());
    ApplyDocumentButton_->setEnabled(Controller_->CanApplyToTuningDocument(Properties_->currentRow()));
    UndoSessionAction_->setEnabled(Controller_->CanUndoSession());
    RedoSessionAction_->setEnabled(Controller_->CanRedoSession());
    const auto& playState = Controller_->PlayState();
    mFastForwardAction->setVisible(isSessionLive == true && playState.FastForwardMultiplier > 1);
    mFastForwardAction->setEnabled(Controller_->CanSetPlayFastForward());
    mFastForwardAction->setChecked(playState.IsFastForwarding);
    const QString fastForwardLabel = playState.IsFastForwarding == true
                                         ? QStringLiteral("Normal speed (1×)")
                                         : QStringLiteral("Fast-forward (%1×)").arg(playState.FastForwardMultiplier);
    mFastForwardAction->setText(fastForwardLabel);
    mFastForwardAction->setToolTip(fastForwardLabel);
    UndoTuningAction_->setEnabled(playState.TuningDocumentAvailable && playState.TuningCanUndo);
    RedoTuningAction_->setEnabled(playState.TuningDocumentAvailable && playState.TuningCanRedo);
    SaveTuningAction_->setEnabled(Controller_->CanSaveTuningDocument());
    DiscardTuningAction_->setEnabled(playState.TuningDocumentAvailable && playState.TuningDocumentDirty);
    NewProjectAction_->setEnabled(caps.CanProjectCreate && Content_->Importing() == false);
    WelcomeNewButton_->setEnabled(caps.CanProjectCreate && Content_->Importing() == false);
    QString newProjectBlocker;
    if (WelcomeNewButton_->isEnabled() == false)
    {
        if (Content_->Importing() == true)
        {
            newProjectBlocker =
                QStringLiteral("New Project is unavailable while content is importing. Wait for the import to finish.");
        }
        else if (Controller_->PlayState().Phase != PlayPhase::Stopped)
        {
            newProjectBlocker =
                QStringLiteral("New Project is unavailable while a play session is running. Stop it first.");
        }
        else if (Controller_->State().Document == DocumentState::ProjectLoaded && Controller_->State().Dirty() == true)
        {
            newProjectBlocker = QStringLiteral(
                "New Project is unavailable while the open project has unsaved changes. Save or close it first.");
        }
        else
        {
            newProjectBlocker = QStringLiteral(
                "New Project is unavailable while another task is running. Wait for it to finish, or stop it.");
        }
    }
    WelcomeNewButton_->setToolTip(newProjectBlocker);
    CloseProjectAction_->setEnabled(caps.CanCloseProject && Content_->Importing() == false &&
                                    AudioLaunchPending_ == false && AudioClosing_ == false);
    CloseProjectAction_->setToolTip(QStringLiteral("Close the project and return to Welcome. Stop active work first."));
    CheckSetupAction_->setEnabled(caps.CanProjectCheck);
    SetupProjectAction_->setEnabled(caps.CanProjectSetup);
    OpenAction_->setEnabled(caps.CanOpen && Content_->Importing() == false);
    RecentMenu_->setEnabled(caps.CanOpen && Content_->Importing() == false &&
                            Controller_->RecentProjects().isEmpty() == false);
    RecentList_->setEnabled(caps.CanOpen && Content_->Importing() == false);
    RecentOpenButton_->setEnabled(caps.CanOpen && Content_->Importing() == false && hasSelectedRecentProject() == true);
    mRecentRemoveButtonOrNull->setEnabled(caps.CanOpen && Content_->Importing() == false &&
                                          hasSelectedRecentProject() == true);
    mRecentRemoveMissingButtonOrNull->setEnabled(caps.CanOpen && Content_->Importing() == false);
    BrowseProjectButton_->setEnabled(caps.CanOpen && Content_->Importing() == false);
    mSampleButtonOrNull->setEnabled(BrowseProjectButton_->isEnabled());
    ClearRecentAction_->setEnabled(caps.CanOpen && Controller_->RecentProjects().isEmpty() == false);
    RenderDocumentActions();
    ReloadAction_->setEnabled(caps.CanReload && Content_->Importing() == false);
    ConfigureAction_->setEnabled(caps.CanConfigure);
    BuildAction_->setEnabled(caps.CanBuild);
    BuildRunAction_->setEnabled(caps.CanBuildRun && AudioLaunchPending_ == false);
#if defined(Q_OS_MACOS)
    mBuildRunWithoutWindowActionOrNull->setEnabled(BuildRunAction_->isEnabled());
#endif
    BuildDebugAction_->setEnabled(caps.CanBuildDebug && AudioLaunchPending_ == false);
    // A built-in Play waiting before its job (save, viewport, spawn check) can be cancelled too.
    StopAction_->setEnabled(caps.CanStop || mPlayProgressOrNull->GetStage() != PlayProgressStage::Hidden);
    SetupReleaseAction_->setEnabled(caps.CanReleaseInit);
    PackageReleaseAction_->setEnabled(caps.CanPackage);
#if defined(Q_OS_WASM)
    ExportProjectAction_->setEnabled(Controller_->State().Document == DocumentState::ProjectLoaded);
    const auto desktop =
        QStringLiteral("Requires the desktop editor: this browser workspace cannot run local tools or native games.");
    for (QAction* action : {CheckSetupAction_,
                            SetupProjectAction_,
                            ConfigureAction_,
                            BuildAction_,
                            BuildRunAction_,
                            BuildDebugAction_,
                            SetupReleaseAction_,
                            PackageReleaseAction_,
                            PlayAction_,
                            BuildReloadAction_})
    {
        action->setToolTip(desktop);
    }
    if (Controller_->State().Dirty())
    {
        MarkBrowserEdited();
    }
#endif
    // The reason sits on the Start page itself, since a disabled button cannot explain itself.
    mWelcomeNewReasonOrNull->setText(WelcomeNewButton_->toolTip());
    mWelcomeNewReasonOrNull->setVisible(WelcomeNewButton_->toolTip().isEmpty() == false);
    ClearAction_->setEnabled(caps.CanClearOutput);
    CopyAction_->setEnabled(caps.CanCopyJobDetails);

    // Lifecycle buttons reuse the same command gates as menus/toolbars.
    ProjectCheckButton_->setEnabled(CheckSetupAction_->isEnabled());
    ProjectCheckButton_->setToolTip(CheckSetupAction_->toolTip());
    ProjectRepairButton_->setEnabled(SetupProjectAction_->isEnabled());
    ProjectRepairButton_->setToolTip(SetupProjectAction_->toolTip());
    ProjectRunButton_->setEnabled(BuildRunAction_->isEnabled());
    ProjectRunButton_->setToolTip(BuildRunAction_->toolTip());
    ProjectStopButton_->setEnabled(StopAction_->isEnabled());
    mChangePlatformsButtonOrNull->setEnabled(caps.CanChangePlatforms);
    // One-click drift repair, gated like Repair Project Setup.
    const bool shouldOfferEditorEngine = ShouldOfferEditorEngine(Controller_->State().EnginePin);
    mUseEditorEngineButtonOrNull->setVisible(shouldOfferEditorEngine);
    mUseEditorEngineButtonOrNull->setEnabled(shouldOfferEditorEngine && SetupProjectAction_->isEnabled());
    const bool canSaveRendering = caps.CanEdit == true && Renderer_->IsDirty() == true && Renderer_->CanSave() == true;
    const bool canSaveBindings = caps.CanEdit == true && mGraphBindingsOrNull->IsDirty() == true;
    const bool canSaveWorldData = caps.CanEdit == true && mWorldDataOrNull->IsDirty() == true;
    ProjectSaveButton_->setEnabled(
        (caps.CanSave == true || canSaveRendering == true || canSaveBindings == true || canSaveWorldData == true) &&
        Content_->Importing() == false);
    mRenderingSettingsOrNull->SetProjectEditable(caps.CanEdit);
    mGraphBindingsSettingsOrNull->SetProjectEditable(caps.CanEdit);
#if defined(Q_OS_WASM)
    ProjectSaveButton_->setText(QStringLiteral("Save and download"));
#endif

    const bool editable = caps.CanEdit;
    NameEdit_->setEnabled(editable);
    ProviderBox_->setEnabled(editable);
    SourceDirEdit_->setEnabled(editable);
    PresetBox_->setEnabled(editable);
    TargetBox_->setEnabled(editable);
    CwdEdit_->setEnabled(editable);
    ArgsList_->setEnabled(editable);
    AddArgButton_->setEnabled(editable);
    RemoveArgButton_->setEnabled(editable);
}

namespace
{
/// Property holding the detail rows a setup details widget shows, so an unchanged status does not rebuild them.
constexpr const char* SHOWN_SETUP_DETAILS_PROPERTY = "shownSetupDetails";

/// Show rows as the setup details form's quiet name and value rows; no rows hides the form.
void ShowSetupDetails(QWidget& inoutDetails, const QList<QPair<QString, QString>>& rows)
{
    QStringList identity;
    for (const QPair<QString, QString>& row : rows)
    {
        identity.append(row.first + QLatin1Char('\n') + row.second);
    }
    inoutDetails.setVisible(rows.isEmpty() == false);
    if (inoutDetails.property(SHOWN_SETUP_DETAILS_PROPERTY).toStringList() == identity)
    {
        return;
    }
    inoutDetails.setProperty(SHOWN_SETUP_DETAILS_PROPERTY, identity);
    QFormLayout* form = qobject_cast<QFormLayout*>(inoutDetails.layout());
    LUDUS_REQUIRE(form != nullptr);
    while (form->rowCount() > 0)
    {
        form->removeRow(0);
    }
    for (const QPair<QString, QString>& row : rows)
    {
        QLabel* label = new QLabel(row.first, &inoutDetails);
        label->setProperty("visualRole", QStringLiteral("secondary"));
        QLabel* value = new QLabel(row.second, &inoutDetails);
        value->setObjectName(QStringLiteral("projectSetupDetail"));
        MarkSelectableValue(*value);
        // One line each: paths and revisions have no spaces to wrap at; the tooltip and a copy hold the whole text.
        value->setWordWrap(false);
        value->setToolTip(row.second);
        form->addRow(label, value);
    }
}

/// How far along a repair is shown, by the phase the controller reports. Phases it does not map show a busy bar.
constexpr foundation::int32 PROGRESS_STARTING = 10;
constexpr foundation::int32 PROGRESS_CONFIGURING = 35;
constexpr foundation::int32 PROGRESS_BUILDING = 70;
constexpr foundation::int32 PROGRESS_PUBLISHING = 90;
constexpr foundation::int32 PROGRESS_COMPLETE = 100;

/// The step a running setup job is on, in the person's words.
[[nodiscard]] QString GetSetupStepText(Phase phase)
{
    switch (phase)
    {
        case Phase::Starting:
            return QStringLiteral("Getting ready");
        case Phase::Configuring:
            return QStringLiteral("Preparing build settings");
        case Phase::Building:
            return QStringLiteral("Building and testing");
        case Phase::Publishing:
            return QStringLiteral("Finishing up");
        case Phase::Idle:
        case Phase::Launching:
        case Phase::Running:
        case Phase::Debugging:
        case Phase::Stopping:
        case Phase::CleanupUnknown:
            break;
    }
    return QStringLiteral("Working");
}

/// Share of a repair done in phase, or none when the phase has no fixed place in the sequence.
[[nodiscard]] std::optional<foundation::int32> GetSetupProgress(Phase phase)
{
    switch (phase)
    {
        case Phase::Starting:
            return PROGRESS_STARTING;
        case Phase::Configuring:
            return PROGRESS_CONFIGURING;
        case Phase::Building:
            return PROGRESS_BUILDING;
        case Phase::Publishing:
            return PROGRESS_PUBLISHING;
        case Phase::Idle:
        case Phase::Launching:
        case Phase::Running:
        case Phase::Debugging:
        case Phase::Stopping:
        case Phase::CleanupUnknown:
            break;
    }
    return std::nullopt;
}
} // namespace

void MainWindow::renderSetupNotice(bool hasSetupProblem)
{
    const WorkspaceState& state = Controller_->State();
    const bool isRepairing = state.Busy() == true && state.ActiveAction == ActionKind::ProjectSetup;
    const bool isChecking = state.Busy() == true && state.ActiveAction == ActionKind::ProjectCheck &&
                            mSetupNoticeStage != SetupNoticeStage::Hidden;
    const SetupNoticeStage previous = mSetupNoticeStage;
    SetupNoticeStage stage = SetupNoticeStage::Hidden;
    if (isRepairing == true || isChecking == true)
    {
        stage = SetupNoticeStage::Working;
    }
    else if (hasSetupProblem == true)
    {
        stage = SetupNoticeStage::NeedsRepair;
    }
    else if ((previous == SetupNoticeStage::Working && state.Result.Kind == Outcome::Success) ||
             previous == SetupNoticeStage::Ready)
    {
        stage = SetupNoticeStage::Ready;
    }
    mSetupNoticeStage = stage;
    if (stage == SetupNoticeStage::Ready && previous != SetupNoticeStage::Ready)
    {
        mSetupReadyTimerOrNull->start();
    }
    else if (stage != SetupNoticeStage::Ready)
    {
        mSetupReadyTimerOrNull->stop();
    }

    bool isShown = false;
    NoticeSeverity severity = NoticeSeverity::Warning;
    QString headline;
    QString detail;
    QString details;
    QString tooltip;
    bool isRepairShown = false;
    bool isProgressShown = false;
    SetupNoticeContent notice;
    switch (stage)
    {
        case SetupNoticeStage::Hidden:
            break;
        case SetupNoticeStage::NeedsRepair: {
            RepairGate gate;
            gate.IsRepairAllowed = SetupProjectAction_->isEnabled();
            gate.IsPlaySessionActive = Controller_->PlayState().Phase != PlayPhase::Stopped;
#if defined(Q_OS_WASM)
            gate.IsBrowser = true;
#endif
            notice = DescribeSetupNotice(state.SetupProblem, GetRepairBlocker(state, gate));
            isShown = state.SetupProblem != mDismissedSetupProblem && mIsViewportFocused == false;
            severity = notice.Severity;
            headline = notice.Headline;
            detail = notice.Detail;
            details = notice.Details;
            tooltip = notice.Tooltip;
            isRepairShown = true;
            break;
        }
        case SetupNoticeStage::Working:
            isShown = true;
            severity = NoticeSeverity::Info;
            headline = isRepairing == true ? QStringLiteral("Repairing your project…")
                                           : QStringLiteral("Checking your project…");
            detail = GetSetupStepText(state.OperationPhase);
            tooltip = QStringLiteral("This can take a few minutes the first time. You can keep working.");
            isProgressShown = true;
            break;
        case SetupNoticeStage::Ready:
            isShown = mIsViewportFocused == false;
            severity = NoticeSeverity::Success;
            headline = QStringLiteral("Your project is ready.");
            detail = QStringLiteral("Setup finished and the project builds.");
            break;
    }
    mSetupNoticeOrNull->SetSeverity(severity);
    mSetupNoticeOrNull->SetHeadline(headline);
    mSetupNoticeOrNull->SetDetail(detail);
    mSetupNoticeOrNull->SetTextToolTip(tooltip);
    mSetupNoticeOrNull->SetDetails(details);
    mSetupNoticeOrNull->SetProgressVisible(isProgressShown);
    if (isProgressShown == true)
    {
        const std::optional<foundation::int32> progress = GetSetupProgress(state.OperationPhase);
        mSetupNoticeOrNull->GetProgress()->setRange(0, progress.has_value() == true ? PROGRESS_COMPLETE : 0);
        mSetupNoticeOrNull->GetProgress()->setValue(progress.value_or(0));
    }
    // Repair is the primary action whenever it is the fix: enabled when it can start, and when it can't, the reason
    // sits in the detail line and the button's tooltip rather than leaving a greyed-out button to explain itself.
    mSetupNoticeRepairOrNull->setText(isRepairShown == true ? notice.ActionLabel : QStringLiteral("Repair project"));
    mSetupNoticeRepairOrNull->setProperty("opensSettings", notice.IsOpeningSettings);
    mSetupNoticeRepairOrNull->setEnabled(notice.IsActionEnabled);
    mSetupNoticeRepairOrNull->setToolTip(notice.ActionTooltip);
    mSetupNoticeRepairOrNull->setVisible(isRepairShown);
    mSetupNoticeCheckOrNull->setVisible(isRepairShown);
    mSetupNoticeCheckOrNull->setEnabled(CheckSetupAction_->isEnabled());
    mSetupNoticeOrNull->GetDismiss()->setVisible(stage == SetupNoticeStage::NeedsRepair ||
                                                 stage == SetupNoticeStage::Ready);
    mSetupNoticeOrNull->setVisible(isShown);
}

void MainWindow::renderReadiness(bool hasSetupProblem, const QString& setupPhrase)
{
    const WorkspaceState& state = Controller_->State();
    NoticeSeverity severity = NoticeSeverity::Info;
    QString phrase;
    QString tooltip;
    if (state.Document != DocumentState::ProjectLoaded)
    {
        mReadinessOrNull->hide();
        return;
    }
    if (mSetupNoticeStage == SetupNoticeStage::Working)
    {
        phrase = QStringLiteral("Setup in progress");
        tooltip = QStringLiteral("Setup is running. You can keep working; the notice above the workspace shows the "
                                 "step.");
    }
    else if (hasSetupProblem == true)
    {
        const SetupGuidance guidance = DescribeSetupProblem(state.SetupProblem);
        severity = guidance.Severity;
        phrase = guidance.StatusPhrase;
        tooltip = QStringLiteral("%1 %2\nSelect to show the repair options.").arg(guidance.Headline, guidance.Fix);
    }
    else if (state.SetupStatus.startsWith(QStringLiteral("CMake setup ready")) == true)
    {
        severity = NoticeSeverity::Success;
        phrase = QStringLiteral("Setup ready");
        tooltip = QStringLiteral("%1\nSelect to check the setup again.").arg(ReplaceResultCodeNames(state.SetupStatus));
    }
    else if (setupPhrase.isEmpty() == false)
    {
        phrase = setupPhrase;
        tooltip = ReplaceResultCodeNames(state.SetupStatus);
    }
    mReadinessOrNull->setVisible(phrase.isEmpty() == false);
    if (phrase.isEmpty() == false)
    {
        mReadinessOrNull->SetReadiness(severity, phrase, tooltip);
    }
}

void MainWindow::showSetupGuidance()
{
    const WorkspaceState& state = Controller_->State();
    if (state.SetupProblem.isEmpty() == true)
    {
        if (CheckSetupAction_->isEnabled() == true)
        {
            CheckSetupAction_->trigger();
        }
        return;
    }
    // A dismissed notice returns with its technical details open, which is what the person asked to see.
    mDismissedSetupProblem.clear();
    mSetupNoticeOrNull->SetDetailsExpanded(true);
    RenderStatus();
    if (mSetupNoticeOrNull->isVisible() == true && mSetupNoticeRepairOrNull->isEnabled() == true)
    {
        mSetupNoticeRepairOrNull->setFocus();
    }
}

void MainWindow::renderWelcomeProblem()
{
    const WorkspaceState& state = Controller_->State();
    const bool isOpenFailure = state.Document != DocumentState::ProjectLoaded && state.Result.Kind == Outcome::Failed;
    mWelcomeProblemOrNull->setVisible(isOpenFailure);
    if (isOpenFailure == false)
    {
        return;
    }
    const SetupGuidance guidance = DescribeSetupProblem(DescribeResultCode(state.Result.Code) + QStringLiteral(".\n") +
                                                        ReplaceResultCodeNames(state.Result.Message));
    StateViewContent content;
    content.Icon = EditorIcon::Warning;
    content.Message = QStringLiteral("That project couldn't be opened.");
    content.Cause = guidance.Headline + (state.Result.Message.isEmpty() == true
                                             ? QString()
                                             : QStringLiteral(" ") + ReplaceResultCodeNames(state.Result.Message));
    content.Fix = QStringLiteral("Choose another project, or correct the project's settings file and open it again.");
    content.ActionLabel = QStringLiteral("Choose Another Project…");
    content.Details =
        QStringLiteral("%1\n%2").arg(QString::fromLatin1(ResultCodeName(state.Result.Code)), state.Result.Message);
    mWelcomeProblemOrNull->SetContent(content);
}

void MainWindow::RenderStatus()
{
    const WorkspaceState& state = Controller_->State();
    const auto& project = state.Saved;
    mProjectFolderOrNull->setText(QDir::toNativeSeparators(QFileInfo(state.DescriptorPath).absolutePath()));
    mProjectFolderOrNull->setToolTip(mProjectFolderOrNull->text());
    mProjectEngineOrNull->setText(project.HasEngine == true
                                      ? QStringLiteral("Ludus %1").arg(project.Engine.Version)
                                      : QStringLiteral("Owned by this project's build definitions"));
    mProjectComponentsOrNull->setText(project.Engine.Components.join(QStringLiteral(", ")));
    if (SettingsSection* sectionOrNull = qobject_cast<SettingsSection*>(mProjectComponentsOrNull->parentWidget()))
    {
        sectionOrNull->GetForm().setRowVisible(mProjectComponentsOrNull,
                                               project.HasEngine == true &&
                                                   project.Engine.Components.isEmpty() == false);
    }
    mSavedProfileOrNull->setText(project.Preset);
    if (mTargetPlatformsRecordPath != state.DescriptorPath || mTargetPlatformsRecordEpoch != state.ProjectEpoch)
    {
        mTargetPlatformsRecordPath = state.DescriptorPath;
        mTargetPlatformsRecordEpoch = state.ProjectEpoch;
        mTargetPlatformsRecord = project.HasEngine == true
                                     ? ReadTargetPlatformsRecord(QFileInfo(state.DescriptorPath).absolutePath())
                                     : TargetPlatformsRecord{};
    }
    QStringList platformNames;
    for (const QString& platform : GetEffectiveTargetPlatforms(mTargetPlatformsRecord.Platforms, project.Preset))
    {
        platformNames.append(DescribeTargetPlatform(platform));
    }
    const QString platformsText = platformNames.join(QStringLiteral(", "));
    if (mTargetPlatformsRecord.Problem.isEmpty() == false)
    {
        mTargetPlatformsOrNull->setText(
            QStringLiteral("%1 (ludus.platforms.json cannot be used; Change platforms… replaces it)")
                .arg(platformsText));
        mTargetPlatformsOrNull->setToolTip(mTargetPlatformsRecord.Problem);
    }
    else
    {
        mTargetPlatformsOrNull->setText(
            mTargetPlatformsRecord.Platforms.isEmpty() == true && platformNames.isEmpty() == false
                ? QStringLiteral("%1 (from the build profile; not recorded yet)").arg(platformsText)
                : platformsText);
        mTargetPlatformsOrNull->setToolTip(QString());
    }
    if (SettingsSection* sectionOrNull =
            qobject_cast<SettingsSection*>(mTargetPlatformsOrNull->parentWidget()->parentWidget()))
    {
        // Target platforms are a version-2 CMake project setting, like the engine requirement.
        sectionOrNull->GetForm().setRowVisible(mTargetPlatformsOrNull->parentWidget(), project.HasEngine == true);
    }
    const QString enginePinProblem =
        state.EnginePin.State != EnginePinState::None && state.EnginePin.State != EnginePinState::Current
            ? state.EnginePin.Message
            : QString();
    const ProjectSetupSummary setupView =
        DescribeProjectSetup(ReplaceResultCodeNames(state.SetupStatus), enginePinProblem);
    mSetupChipOrNull->SetStatus(setupView.Tone, setupView.Chip);
    ProjectSetupStatus_->setText(setupView.Summary);
    ShowSetupDetails(*mSetupDetailsOrNull, setupView.Details);
    const bool hasSetupProblem =
        state.Document == DocumentState::ProjectLoaded && state.SetupProblem.isEmpty() == false;
    if (hasSetupProblem == false)
    {
        mDismissedSetupProblem.clear();
    }
    renderSetupNotice(hasSetupProblem);
    renderWelcomeProblem();

    QString next;
#if defined(Q_OS_WASM)
    next = IsBrowserFolderWritable(state.DescriptorPath) == true
               ? QStringLiteral("Saves go to this project's folder on disk. Use the desktop editor to repair setup "
                                "and build your project. Browser Play runs a shipped sample; it does not rebuild your "
                                "changes.")
               : QStringLiteral("Download your changes to keep them. Use the desktop editor to repair setup and build "
                                "your project. Browser Play runs a shipped sample; it does not rebuild your changes.");
#else
    if (state.OperationPhase == Phase::CleanupUnknown)
    {
        next =
            QStringLiteral("Process cleanup could not be confirmed. Open Output and copy job details before recovery.");
    }
    else if (state.Busy())
    {
        next =
            QStringLiteral("An operation is in progress. Follow its progress in Output; Stop requests cancellation.");
    }
    else if (Controller_->PlayState().Phase != PlayPhase::Stopped)
    {
        next =
            QStringLiteral("A live session is open. Use its inspector and Live Play controls, or Stop before repairing "
                           "setup or launching the game separately.");
    }
    else if (state.Dirty())
    {
        next = QStringLiteral("Save your project settings before checking setup, repairing, or building. "
                              "Other work areas save their own documents separately.");
    }
    else if (project.Version == 1 && project.ProviderKind == Provider::Cmake)
    {
        next = QStringLiteral("Reopen this project in the desktop Editor and choose Update Project to enable "
                              "Project → Repair Project Setup.");
    }
    else if (project.ProviderKind != Provider::Cmake)
    {
        next = QStringLiteral("This project owns its engine and build setup. Use Build → Configure / Refresh Targets "
                              "to discover executables, then Build and Launch. SDK repair is available for version-2 "
                              "CMake game projects. Build and launch details exposes this project's settings.");
    }
    else
    {
        next = QStringLiteral("Check setup to verify this computer's tools and engine. Repair setup fixes missing or "
                              "stale settings and verifies a build and tests. Build and launch starts the saved target "
                              "in a separate window. Open Content, Scene, Audio or Scripts to work on game content.");
    }
#endif
    ProjectNextStep_->setText(next);
    QString phase;
    switch (state.OperationPhase)
    {
        case Phase::Idle:
            phase = QStringLiteral("Idle");
            break;
        case Phase::Starting:
            phase = QStringLiteral("Starting");
            break;
        case Phase::Configuring:
            phase = QStringLiteral("Configuring");
            break;
        case Phase::Building:
            phase = QStringLiteral("Building");
            break;
        case Phase::Publishing:
            phase = QStringLiteral("Publishing generation");
            break;
        case Phase::Launching:
            phase = QStringLiteral("Launching");
            break;
        case Phase::Debugging:
            phase = QStringLiteral("RAD session open");
            break;
        case Phase::Running:
            if (Controller_->IsGameWindowLaunch() == true)
            {
                phase = Controller_->IsRuntimeReady() == true ? QStringLiteral("Game window opened")
                                                              : QStringLiteral("Waiting for game window");
                break;
            }
            phase = QStringLiteral("Process running");
            break;
        case Phase::Stopping:
            phase = QStringLiteral("Stopping");
            break;
        case Phase::CleanupUnknown:
            phase = QStringLiteral("Cleanup unknown");
            break;
    }

    // The line is a glance, not a log: what the Editor is doing, then at most a short result, each a phrase. Whether
    // the project can build and run is not activity, so it never joins this line; the readiness item beside it says
    // that, and the banner and Error List carry the full text. The tooltip keeps the result's whole message.
    // While the built-in player runs, the line says what is playing. The last result says nothing about the game, so
    // it waits until it ends; the notice above the toolbar says how to control it.
    const bool isPlaying =
        mPlayProgressOrNull->GetStage() == PlayProgressStage::Controllable && state.OperationPhase == Phase::Running;
    if (isPlaying == true)
    {
        phase = mIsPlayUnsaved == true ? QStringLiteral("Playing %1 (unsaved edits)").arg(mPlayWorldName)
                                       : QStringLiteral("Playing %1").arg(mPlayWorldName);
    }
    QStringList parts{state.OperationPhase == Phase::Idle ? QStringLiteral("Ready") : phase};
    // A failed setup check is described by the setup problem, in its own words; a generic code description beside
    // it would say something different about the same event.
    const bool isResultExplainedBySetup = hasSetupProblem == true && state.Result.Kind == Outcome::Failed;
    const QString setupSummary = ReplaceResultCodeNames(state.SetupStatus.section(QLatin1Char('\n'), 0, 0));
    const QString resultSummary = ReplaceResultCodeNames(state.Result.Message.section(QLatin1Char('\n'), 0, 0));
    // Only a message's headline, the part before any colon: "Setup checked: presets, SDKs, tools…" reads
    // "Setup checked". The tooltip keeps the rest.
    const auto headline = [](const QString& text) { return text.section(QStringLiteral(": "), 0, 0).trimmed(); };
    if (isPlaying == false && state.Result.Kind == Outcome::Success && resultSummary.isEmpty() == false)
    {
        parts.append(headline(resultSummary));
    }
    else if (isPlaying == false && state.Result.Kind != Outcome::None && isResultExplainedBySetup == false)
    {
        parts.append(QStringLiteral("Last result: %1").arg(DescribeResultCode(state.Result.Code)));
    }
    if (state.OperationPhase == Phase::CleanupUnknown)
    {
        parts.append(QStringLiteral("Recovery required; see Copy Job Details"));
    }
    // The setup state that is neither a problem nor a check result, for the readiness item: only the part of the
    // saved status before its first colon, so "Browser workspace: ..." reads "Browser workspace".
    const bool isSetupPhraseShown = isPlaying == false && setupSummary.isEmpty() == false &&
                                    setupSummary.startsWith(QStringLiteral("CMake setup ready")) == false;
    renderReadiness(hasSetupProblem, isSetupPhraseShown == true ? headline(setupSummary) : QString());
    const QString status = parts.join(GetDocumentQualifierSeparator());
    StatusLabel_->setText(status);
    renderActivity();
    QStringList details{status};
    const QString resultDetail = ReplaceResultCodeNames(state.Result.Message);
    if (resultDetail.isEmpty() == false)
    {
        details.append(resultDetail);
    }
    StatusLabel_->setToolTip(details.join(QLatin1Char('\n')));

    if (state.OperationPhase == Phase::Debugging)
    {
        RuntimeLabel_->setText(
            QStringLiteral("Set breakpoints, Run and Step in RAD. The game may be paused or running. "
                           "Stop ends this debugger session and its game."));
    }
    else if (Controller_->PlayState().Phase != PlayPhase::Stopped)
    {
        const auto& play = Controller_->PlayState();
        // The host's Busy reply to an interrupted Step names protocol commands; name the Editor's controls instead.
        const QString message =
            play.IsPausedInScript() == true
                ? QStringLiteral("Paused inside a script. Continue or step it in Scripts to finish this tick; Play "
                                 "then stays paused.")
                : play.Message;
        RuntimeLabel_->setText(QStringLiteral("Play session %1 · generation %2 · PID %4\n%3")
                                   .arg(play.Session, play.Generation, message)
                                   .arg(play.HostPid));
    }
    else if (state.OperationPhase == Phase::Running)
    {
        if (Controller_->IsGameWindowLaunch() == true)
        {
            RuntimeLabel_->setText(Controller_->IsRuntimeReady() == true
                                       ? QStringLiteral("%1 opened a game window.").arg(project.Target)
                                       : QStringLiteral("Waiting for %1 to open a game window.").arg(project.Target));
        }
        else
        {
            RuntimeLabel_->setText(QStringLiteral(
                "The project executable is running. See Output for runtime messages and Copy Job Details "
                "for the launch command."));
        }
    }
    else if (Controller_->PlayState().Epoch == state.ProjectEpoch &&
             Controller_->PlayState().StartupError.isEmpty() == false)
    {
        RuntimeLabel_->setText(Controller_->PlayState().StartupError);
    }
    else if (state.Result.Code == ResultCode::GameWindowMissing ||
             (state.Result.Stage == Phase::Launching && state.Result.Code == ResultCode::InvalidProject))
    {
        RuntimeLabel_->setText(state.Result.Message);
    }
    else
    {
        RuntimeLabel_->setText(QStringLiteral("No runtime."));
    }
}

void MainWindow::OnDebuggerSetupRequested()
{
    if (Controller_->Caps().CanBuildDebug == false)
    {
        return;
    }
    const uint64 epoch = Controller_->State().ProjectEpoch;
    const QString digest = Controller_->State().SavedDigest;
    auto* dialog =
        new QMessageBox(QMessageBox::Information,
                        QStringLiteral("Set Up RAD Debugger"),
                        QStringLiteral("RAD is unavailable. Set Up downloads and builds the pinned debugger locally, "
                                       "then continues debugging. Missing system dependencies are listed in Output. "
                                       "You can also choose an existing RAD executable."),
                        QMessageBox::Cancel,
                        this);
    dialog->setObjectName(QStringLiteral("debuggerSetupDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* setup = dialog->addButton(QStringLiteral("Set Up RAD"), QMessageBox::AcceptRole);
    setup->setObjectName(QStringLiteral("setupRadButton"));
    auto* choose = dialog->addButton(QStringLiteral("Choose Existing Installation..."), QMessageBox::ActionRole);
    choose->setObjectName(QStringLiteral("chooseRadButton"));
    dialog->setDefaultButton(QMessageBox::Cancel);
    connect(dialog, &QMessageBox::finished, this, [this, dialog, setup, choose, epoch, digest](int) {
        const auto current = [this, epoch, digest]() {
            return Controller_->Caps().CanBuildDebug && Controller_->State().ProjectEpoch == epoch &&
                   Controller_->State().SavedDigest == digest;
        };
        if (current() == false)
        {
            return;
        }
        if (dialog->clickedButton() == setup)
        {
            launchAfterPreview(LaunchAction::Debug, {}, true);
        }
        else if (dialog->clickedButton() == choose)
        {
            auto* picker = new QFileDialog(this, QStringLiteral("Choose RAD Executable"));
            picker->setAttribute(Qt::WA_DeleteOnClose);
            picker->setFileMode(QFileDialog::ExistingFile);
            connect(picker, &QFileDialog::fileSelected, this, [this, current](const QString& path) {
                if (current())
                {
                    launchAfterPreview(LaunchAction::Debug, path);
                }
            });
            picker->open();
        }
    });
    dialog->open();
}

void MainWindow::offerProjectUpdate()
{
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    const QString digest = Controller_->State().SavedDigest;
    const QString engineVersion = QString::fromLatin1(foundation::version_string().data());
    QMessageBox* dialog = CreateProjectUpdateDialog(this, Controller_->State().Saved.Name, engineVersion);
    connect(dialog, &QMessageBox::finished, this, [this, dialog, epoch, digest, engineVersion](int) {
        if (dialog->buttonRole(dialog->clickedButton()) == QMessageBox::AcceptRole &&
            Controller_->State().ProjectEpoch == epoch && Controller_->State().SavedDigest == digest)
        {
            Controller_->MigrateProject(engineVersion);
        }
    });
    dialog->open();
}

void MainWindow::OnSetupProject()
{
    const auto epoch = Controller_->State().ProjectEpoch;
    const ProjectDescriptor& saved = Controller_->State().Saved;
    ProjectSetupDialog* dialog =
        new ProjectSetupDialog(QFileInfo(Controller_->State().DescriptorPath).absolutePath(),
                               this,
                               {
                                   .ExpectedFlavor = GetFlavorForProfile(saved.Preset),
                                   .ToolingRoot = Controller_->Tooling().ToolingRoot,
                                   .EngineVersion = saved.HasEngine == true ? saved.Engine.Version : QString(),
                                   .TargetTriple = GetTargetTripleForProfile(saved.Preset),
                                   .SdkStoreRoot = GetDefaultSdkStoreRoot(),
                               });
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::accepted, this, [this, dialog, epoch]() {
        if (Controller_->State().ProjectEpoch == epoch)
        {
            const auto options = dialog->Options();
            Controller_->SetupProject(options.Sdk, options.WebSdk, options.PrepareEngine, options.DisableWeb);
        }
    });
    dialog->open();
}

bool MainWindow::ConfirmProjectChange(const QString& action)
{
    CommitProjectFields();
    const bool areBindingsDirty = mGraphBindingsOrNull->IsDirty() == true;
    if (Renderer_->ConfirmLeaveWorldData() == false)
    {
        return false;
    }
    if (Controller_->State().Document != DocumentState::ProjectLoaded ||
        (Controller_->State().Dirty() == false && areBindingsDirty == false && mWorldDataOrNull->IsDirty() == false))
    {
        return true;
    }
    const QMessageBox::StandardButton choice =
        QMessageBox::question(this,
                              QStringLiteral("Unsaved project settings"),
                              QStringLiteral("Save project settings before %1?").arg(action),
                              QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                              QMessageBox::Cancel);
    if (choice == QMessageBox::Save)
    {
        if (areBindingsDirty == true && mGraphBindingsOrNull->SaveAndWait() == false)
        {
            // Keep the draft and the project open: the section shows the failing field and its repair.
            showGraphBindings(mGraphBindingsSettingsOrNull->GetSelectedScope());
            QMessageBox::warning(this,
                                 QStringLiteral("Graph bindings not saved"),
                                 mGraphBindingsOrNull->GetMessage().isEmpty() == true
                                     ? QStringLiteral("The graph bindings could not be saved. Repair them in Project "
                                                      "Settings, then try again.")
                                     : mGraphBindingsOrNull->GetMessage());
            return false;
        }
        if (saveWorldData() == false)
        {
            return false;
        }
        return Controller_->State().Dirty() == false || SaveProjectSettings();
    }
    return choice == QMessageBox::Discard;
}

void MainWindow::OnNewProject()
{
    if (Controller_->Caps().CanProjectCreate == false || Content_->Importing() ||
        (Audio_->ConfirmDiscard() == false || Scripts_->ConfirmDiscard() == false ||
         World_->ConfirmDiscard() == false || Renderer_->ConfirmDiscard() == false) ||
        mCodeArea->ConfirmDiscardAll() == false || Configuration_->ConfirmProjectSwitch({}) == false ||
        ConfirmProjectChange(QStringLiteral("creating another project")) == false)
    {
        return;
    }
    Audio_->StopPreview();
    auto* dialog = new ProjectCreationDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::accepted, this, [this, dialog]() {
        Controller_->CreateProject(dialog->Options());
#if defined(Q_OS_WASM)
        // The browser creates the project synchronously; a failure has no job output to follow.
        const LastResult& result = Controller_->State().Result;
        if (result.Kind == Outcome::Failed)
        {
            QMessageBox::warning(this, QStringLiteral("New Project"), result.Message);
        }
#endif
    });
    dialog->open();
}

void MainWindow::OnCloseProject()
{
    if (Controller_->Caps().CanCloseProject == false || Content_->Importing() || AudioLaunchPending_ || AudioClosing_ ||
        (Audio_->ConfirmDiscard() == false || Scripts_->ConfirmDiscard() == false ||
         World_->ConfirmDiscard() == false || Renderer_->ConfirmDiscard() == false) ||
        mCodeArea->ConfirmDiscardAll() == false || Configuration_->ConfirmProjectSwitch({}) == false ||
        ConfirmProjectChange(QStringLiteral("closing the project")) == false)
    {
        return;
    }
    Audio_->StopPreview();
    // Confirmation authorizes this discard; reset through the model's edit gate.
    if (Controller_->State().Dirty())
    {
        Controller_->EditDraft(Controller_->State().Saved);
    }
    (void)Controller_->CloseProject();
}

void MainWindow::ShowShortcuts()
{
    // The same entries as the command palette: whatever the menus hold, grouped by menu.
    ShortcutList* list = new ShortcutList(CollectWindowPaletteEntries(*this), this);
    list->open();
}

void MainWindow::showCommandPalette(bool isEnabledOnly)
{
    LUDUS_PROFILE_SCOPE(EditorOpenCommandPalette);
    // Built on demand and deleted on close, so a closed palette costs nothing.
    CommandPalette* palette = new CommandPalette(CollectWindowPaletteEntries(*this), isEnabledOnly, this);
    palette->open();
}

void MainWindow::OnSetupRelease()
{
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QStringLiteral("Set Up Releases"));
    auto* layout = new QFormLayout(dialog);
    auto* platform = new QComboBox(dialog);
#if defined(Q_OS_MACOS)
    platform->addItem(QStringLiteral("macOS app"), QStringLiteral("macos"));
#else
    platform->addItem(QStringLiteral("Linux native"), QStringLiteral("linux-x64"));
#endif
    platform->addItem(QStringLiteral("Browser (Emscripten)"), QStringLiteral("web"));
    auto* target = new QLineEdit(dialog);
    target->setPlaceholderText(QStringLiteral("username/game (optional)"));
    auto* note = new QLabel(dialog);
    const auto updateNote = [note, platform]() {
        if (platform->currentData().toString() == QStringLiteral("macos"))
        {
            note->setText(
                QStringLiteral("Save release files and a GitHub package workflow into this project's repository. "
                               "Configure a matching Release SDK on GitHub. macOS creates an ad-hoc signed app; "
                               "Developer ID signing and notarization require a separate workflow. "
                               "Setup never uploads or overwrites existing files."));
        }
        else
        {
            note->setText(QStringLiteral(
                "Save release files and an itch.io GitHub workflow into this project's repository. "
                "Set ITCH_IO_TARGET on GitHub if left blank, and BUTLER_API_KEY in the itch-release environment. "
                "Setup never uploads or overwrites existing files."));
        }
    };
    connect(platform, &QComboBox::currentIndexChanged, dialog, updateNote);
    updateNote();
    note->setWordWrap(true);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Set Up"));
    layout->addRow(QStringLiteral("Platform"), platform);
    layout->addRow(QStringLiteral("itch.io project"), target);
    layout->addRow(note);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::accepted, this, [this, platform, target]() {
        Controller_->SetupRelease(platform->currentData().toString(), target->text().trimmed());
    });
    dialog->open();
}

void MainWindow::OnPackageRelease()
{
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("packageReleaseDialog"));
    dialog->setWindowTitle(QStringLiteral("Package Release"));
    auto* layout = new QFormLayout(dialog);
    auto* profile = new QComboBox(dialog);
    profile->setEditable(true);
#if defined(Q_OS_MACOS)
    profile->addItem(QString(WORLD_RELEASE_PROFILE));
    profile->addItem(QStringLiteral("macos-release"));
    const QDir project(QFileInfo(Controller_->State().DescriptorPath).absolutePath());
    if (project.exists(QString::fromLatin1(PLAY_START_FILE_NAME)) == false ||
        project.exists(QStringLiteral("ludus.release.json")) == true)
    {
        profile->setCurrentIndex(1);
    }
#else
    profile->addItem(QStringLiteral("linux-release"));
#endif
    profile->addItem(QStringLiteral("web-release"));
    auto* version = new QLineEdit(QStringLiteral("0.1.0"), dialog);
    auto* sdk = new QLineEdit(dialog);
    sdk->setObjectName(QStringLiteral("packageReleaseSdk"));
    sdk->setPlaceholderText(QStringLiteral("Leave empty to use the project's Release engine"));
    sdk->setToolTip(QStringLiteral("If the project has no Release engine, Ludus uses the one prepared for this "
                                   "editor or offers to prepare it. Enter a folder to use another SDK."));
    auto* note = new QLabel(dialog);
    note->setWordWrap(true);
    const auto updateNote = [this, profile, note]() {
        if (profile->currentText() != WORLD_RELEASE_PROFILE)
        {
            note->setText(
                QStringLiteral("Build and validate the configured game package. The package directory appears "
                               "in Output. Browser projects use the web-emscripten-release preset."));
            return;
        }
        const QString root = QFileInfo(Controller_->State().DescriptorPath).absolutePath();
        PlayStartSettings start;
        QString error;
        if (ReadPlayStartSettings(root, start, error) != PlayStartReadStatus::Ok)
        {
            note->setText(QStringLiteral("Save a first-person Raster Starting World in Play Settings. %1").arg(error));
            return;
        }
        note->setText(QStringLiteral("Package the saved Raster World %1 at spawn %2, including its cooked content. "
                                     "The verified package directory appears in Output.")
                          .arg(start.World, start.Spawn));
    };
    connect(profile, &QComboBox::currentTextChanged, dialog, updateNote);
    updateNote();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Package"));
    layout->addRow(QStringLiteral("Package profile"), profile);
    layout->addRow(QStringLiteral("Version"), version);
    layout->addRow(QStringLiteral("SDK"), sdk);
    layout->addRow(note);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, profile, version, sdk]() {
        const QString selectedProfile = profile->currentText();
        const QString releaseVersion = version->text().trimmed();
        const QString releaseSdk = sdk->text().trimmed();
        dialog->accept();
        if (selectedProfile == WORLD_RELEASE_PROFILE)
        {
            packageWorldRelease(releaseVersion, releaseSdk);
        }
        else
        {
            Controller_->PackageRelease(selectedProfile, releaseVersion, releaseSdk);
        }
    });
    dialog->open();
}

PlayOnDeviceSnapshot MainWindow::capturePlayOnDeviceSnapshot() const
{
    PlayOnDeviceSnapshot snapshot;
    const QString descriptorPath = Controller_->State().DescriptorPath;
    if (descriptorPath.isEmpty() == false)
    {
        const QString canonicalDescriptor = QFileInfo(descriptorPath).canonicalFilePath();
        snapshot.ProjectRoot =
            QFileInfo(canonicalDescriptor.isEmpty() == false ? canonicalDescriptor : descriptorPath).absolutePath();
    }
    if (snapshot.ProjectRoot.isEmpty() == false)
    {
        PlayStartSettings start;
        QString startError;
        const PlayStartReadStatus readStatus = ReadPlayStartSettings(snapshot.ProjectRoot, start, startError);
        if (readStatus == PlayStartReadStatus::Ok || readStatus == PlayStartReadStatus::UnsupportedRenderer)
        {
            snapshot.StartingWorld = start.World;
        }
        snapshot.OutputDirectory = GetDefaultPlayOnDeviceOutputDirectory(snapshot.ProjectRoot);
    }
    if (World_ != nullptr)
    {
        const QString worldPath = World_->Path();
        if (worldPath.isEmpty() == false && snapshot.ProjectRoot.isEmpty() == false)
        {
            const QString canonicalWorld = QFileInfo(worldPath).canonicalFilePath();
            const QString relative =
                QDir(snapshot.ProjectRoot)
                    .relativeFilePath(canonicalWorld.isEmpty() == false ? canonicalWorld : worldPath);
            if (relative.isEmpty() == false && relative.startsWith(QStringLiteral("../")) == false &&
                QDir::isAbsolutePath(relative) == false)
            {
                snapshot.RelativeWorld = relative;
            }
        }
        snapshot.HasUnsavedAppliedEdits = World_->Dirty();
        snapshot.HasUnappliedEdits = World_->HasUnappliedEdits();
        snapshot.UnappliedEditCount = World_->GetUnappliedEditCount();
        snapshot.IsSceneBusy = World_->IsSceneBusy();
        RenderPreview& preview = World_->GetRenderPreview();
        PreviewStartView view;
        const QSize drawable = preview.GetDrawableSize();
        snapshot.HasCamera = true;
        snapshot.IsPerspectiveCamera = preview.TryDescribeStartView(view);
        if (snapshot.IsPerspectiveCamera == true)
        {
            snapshot.Camera =
            {
                .View = view,
                .Width = drawable.width() > 0 ? static_cast<foundation::uint32>(drawable.width()) : 0U,
                .Height = drawable.height() > 0 ? static_cast<foundation::uint32>(drawable.height()) : 0U,
            };
        }
    }
    if (Renderer_ != nullptr)
    {
        snapshot.Graph = Renderer_->GetDeviceDemoGraphState();
    }
    const ToolingPaths& tooling = Controller_->Tooling();
    snapshot.PythonPath = tooling.PythonPath;
    snapshot.ToolingRoot = tooling.ToolingRoot;
    snapshot.EditorExecutable = tooling.EditorExecutablePath.isEmpty() == false
                                    ? tooling.EditorExecutablePath
                                    : QCoreApplication::applicationFilePath();
    return snapshot;
}

void MainWindow::openPlayOnDevice(bool shouldStartImmediately)
{
#if defined(Q_OS_WASM)
    Q_UNUSED(shouldStartImmediately);
    return;
#else
    if (Controller_->State().Document != DocumentState::ProjectLoaded)
    {
        return;
    }
    const PlayOnDeviceSnapshot snapshot = capturePlayOnDeviceSnapshot();
    PlayOnDeviceSettings settings = ReadPlayOnDeviceSettings(QSettings());
    if (settings.PlayerAppPath.isEmpty() == true)
    {
        settings.PlayerAppPath = FindDefaultDevicePlayerApp(snapshot.ToolingRoot, snapshot.EditorExecutable);
    }
    if (mPlayOnDeviceDialogOrNull == nullptr)
    {
        mPlayOnDeviceDialogOrNull = new PlayOnDeviceDialog(this);
        connect(mPlayOnDeviceDialogOrNull,
                &PlayOnDeviceDialog::SettingsChanged,
                this,
                [this](const PlayOnDeviceSettings& updated) {
                    QSettings store;
                    WritePlayOnDeviceSettings(store, updated);
                    RenderCapabilities();
                });
        connect(mPlayOnDeviceDialogOrNull, &PlayOnDeviceDialog::RefreshSnapshotRequested, this, [this]() {
            if (mPlayOnDeviceDialogOrNull != nullptr)
            {
                mPlayOnDeviceDialogOrNull->SetSnapshot(capturePlayOnDeviceSnapshot());
            }
        });
        connect(mPlayOnDeviceDialogOrNull, &PlayOnDeviceDialog::BuildAndPreviewRequested, this, [this]() {
            if (Renderer_ != nullptr)
            {
                static_cast<void>(Renderer_->BuildAndPreview());
            }
        });
        connect(mPlayOnDeviceDialogOrNull, &PlayOnDeviceDialog::DeployRequested, this, [this]() {
            if (mPlayOnDeviceDialogOrNull == nullptr || World_ == nullptr)
            {
                return;
            }
            const PlayOnDeviceSnapshot frozenSnapshot = capturePlayOnDeviceSnapshot();
            mPlayOnDeviceDialogOrNull->SetSnapshot(frozenSnapshot);
            static_cast<void>(mPlayOnDeviceDialogOrNull->StartDeploy(World_->Document()));
        });
        connect(mPlayOnDeviceDialogOrNull, &PlayOnDeviceDialog::ReinstallRequested, this, [this]() {
            if (mPlayOnDeviceDialogOrNull == nullptr)
            {
                return;
            }
            mPlayOnDeviceDialogOrNull->SetSnapshot(capturePlayOnDeviceSnapshot());
            static_cast<void>(mPlayOnDeviceDialogOrNull->StartReinstall());
        });
        connect(mPlayOnDeviceDialogOrNull,
                &PlayOnDeviceDialog::JobFinished,
                this,
                [this](const PlayOnDeviceOutcome& outcome) {
                    if (StatusLabel_ != nullptr)
                    {
                        StatusLabel_->setText(outcome.Summary);
                    }
                    RenderCapabilities();
                });
    }
    mPlayOnDeviceDialogOrNull->SetSettings(settings);
    mPlayOnDeviceDialogOrNull->SetSnapshot(snapshot);
    mPlayOnDeviceDialogOrNull->show();
    mPlayOnDeviceDialogOrNull->raise();
    mPlayOnDeviceDialogOrNull->activateWindow();
    if (shouldStartImmediately == true && mPlayOnDeviceDialogOrNull->IsJobActive() == false && World_ != nullptr)
    {
        static_cast<void>(mPlayOnDeviceDialogOrNull->StartDeploy(World_->Document()));
    }
#endif
}

void MainWindow::packageWorldRelease(const QString& version, const QString& sdk)
{
    const QString root = QFileInfo(Controller_->State().DescriptorPath).absolutePath();
    PlayStartSettings start;
    QString error;
    if (ReadPlayStartSettings(root, start, error) != PlayStartReadStatus::Ok)
    {
        QMessageBox::warning(
            this,
            QStringLiteral("Set the Starting World"),
            QStringLiteral("Save a first-person Raster Starting World in Play Settings. %1").arg(error));
        return;
    }
    const QFileInfo savedWorld(QDir(root).filePath(start.World));
    const QString expectedWorld = savedWorld.canonicalFilePath();
    const bool hasWorldEdits = World_->Dirty() == true && expectedWorld.isEmpty() == false &&
                               QFileInfo(World_->Path()).canonicalFilePath() == expectedWorld;
    const bool hasScriptEdits = Scripts_->Dirty();
    if (hasWorldEdits == false && hasScriptEdits == false)
    {
        finishWorldReleaseSave(version, sdk, {}, Controller_->State().ProjectEpoch);
        return;
    }
    QMessageBox notice(QMessageBox::Question,
                       QStringLiteral("Save Before Packaging"),
                       QStringLiteral("Release uses the saved Starting World and scripts. Save the pending edits "
                                      "and continue packaging?"),
                       QMessageBox::Cancel,
                       this);
    notice.setObjectName(QStringLiteral("worldReleaseSaveConfirm"));
    QPushButton* save = notice.addButton(QStringLiteral("Save and Continue"), QMessageBox::AcceptRole);
    notice.setDefaultButton(QMessageBox::Cancel);
    static_cast<void>(notice.exec());
    if (notice.clickedButton() != save)
    {
        return;
    }
    if ((hasScriptEdits == true && Scripts_->Save() == false) || (hasWorldEdits == true && World_->Save() == false))
    {
        QMessageBox::warning(
            this,
            QStringLiteral("Release Was Not Started"),
            QStringLiteral("Resolve the save error in the World or Scripts workspace and package again."));
        return;
    }
    finishWorldReleaseSave(version,
                           sdk,
                           hasWorldEdits == true ? expectedWorld : QString(),
                           Controller_->State().ProjectEpoch);
}

void MainWindow::finishWorldReleaseSave(const QString& version,
                                        const QString& sdk,
                                        const QString& expectedWorld,
                                        foundation::uint64 projectEpoch)
{
    if (Controller_->State().ProjectEpoch != projectEpoch ||
        (expectedWorld.isEmpty() == false && QFileInfo(World_->Path()).canonicalFilePath() != expectedWorld))
    {
        return;
    }
    if (expectedWorld.isEmpty() == false && World_->IsSavePending() == true)
    {
        QTimer::singleShot(RELEASE_SAVE_POLL_MILLISECONDS, this, [this, version, sdk, expectedWorld, projectEpoch]() {
            finishWorldReleaseSave(version, sdk, expectedWorld, projectEpoch);
        });
        return;
    }
    if ((expectedWorld.isEmpty() == false && World_->Dirty() == true) || Scripts_->Dirty() == true)
    {
        QMessageBox::warning(this,
                             QStringLiteral("Release Was Not Started"),
                             QStringLiteral("Save the remaining World or Scripts edits, then package again."));
        return;
    }
    if (Controller_->Caps().CanPackage == false)
    {
        StatusLabel_->setText(QStringLiteral("Finish the current task and save Project Settings, then package again."));
        return;
    }
    showToolWindow(OutputDock_);
    Controller_->PackageRelease(QString(WORLD_RELEASE_PROFILE), version, sdk);
}

bool MainWindow::ShouldRestart() const noexcept
{
    return mShouldRestart;
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    ProfilingController& profiling = mProfilingPanel->GetController();
    if (profiling.GetState() == ProfilingState::Recording)
    {
        profiling.Stop();
    }
    if (profiling.GetState() == ProfilingState::Finalizing || profiling.HasUnsavedSnapshot() == true)
    {
        mShouldRestart = false;
        showToolWindow(mProfilingDock);
        statusBar()->showMessage(QStringLiteral("Finish saving or discard the profiling recording, then close again."));
        event->ignore();
        return;
    }
    if (AudioClosing_ == false)
    {
        if (ConfirmProjectChange(mShouldRestart == true ? QStringLiteral("restarting") : QStringLiteral("quitting")) ==
            false)
        {
            mShouldRestart = false;
            event->ignore();
            return;
        }
        if ((Audio_->ConfirmDiscard() == false || Scripts_->ConfirmDiscard() == false ||
             World_->ConfirmDiscard() == false || Renderer_->ConfirmDiscard() == false) ||
            Configuration_->ConfirmDiscard() == false || mCodeArea->ConfirmDiscardAll() == false)
        {
            mShouldRestart = false;
            event->ignore();
            return;
        }
        // Make the recovery journal current before quitting: saved buffers drop
        // their entries and a pending debounced checkpoint is not lost.
        mCodeArea->FlushRecovery();
        const bool isBusy = Controller_->Caps().CanCloseImmediately == false || Content_->Importing();
        if (isBusy && CloseConfirmed_ == false)
        {
            const auto choice = QMessageBox::question(
                this,
                QStringLiteral("Operation running"),
                QStringLiteral("An operation is running. Stop it and close, or keep the editor open?"),
                QMessageBox::Close | QMessageBox::Cancel);
            if (choice != QMessageBox::Close)
            {
                mShouldRestart = false;
                event->ignore();
                return;
            }
            CloseConfirmed_ = true;
        }
        World_->StopPreview();
        AudioClosing_ = true;
        Audio_->ShutdownPreview();
        Content_->Shutdown();
        if (Controller_->Caps().CanCloseImmediately == false)
        {
            (void)Controller_->RequestClose();
        }
    }
    if (Audio_->PreviewFinished() == false || Content_->Finished() == false)
    {
        event->ignore();
        QTimer::singleShot(20, this, [this]() { close(); });
        return;
    }
    if (Controller_->Caps().CanCloseImmediately)
    {
        SaveWorkspaceLayout();
        event->accept();
        return;
    }
    event->ignore();
}

void MainWindow::RenderProperties()
{
    const auto& snapshot = Controller_->PlayState();
    const QString stamp = QString::fromUtf8(QJsonDocument(snapshot.Properties).toJson(QJsonDocument::Compact));
    if (stamp == PropertiesStamp_)
    {
        return;
    }
    PropertiesStamp_ = stamp;
    const QSignalBlocker blocker(Properties_);
    Properties_->setRowCount(static_cast<int>(snapshot.Properties.size()));
    for (int row = 0; row < snapshot.Properties.size(); ++row)
    {
        const auto property = snapshot.Properties.at(row).toObject();
        const int kind = property.value(QStringLiteral("kind")).toInt(-1);
        QString text;
        if (kind == 2)
        {
            const auto bits = static_cast<foundation::uint32>(property.value(QStringLiteral("bits")).toInteger());
            foundation::float32 value = 0.0F;
            std::memcpy(&value, &bits, sizeof(value));
            text = QString::number(static_cast<foundation::float64>(value), 'g', 9);
        }
        else if (kind == 0)
        {
            text = property.value(QStringLiteral("value")).toBool() ? QStringLiteral("true") : QStringLiteral("false");
        }
        else if (kind == 4)
        {
            text = property.value(QStringLiteral("value")).toString();
        }
        else
        {
            text = QString::number(property.value(QStringLiteral("value")).toInteger());
        }
        auto* name = new QTableWidgetItem(property.value(QStringLiteral("label")).toString());
        auto* value = new QTableWidgetItem(text);
        const bool writable = property.value(QStringLiteral("writable")).toBool();
        if (writable == false)
        {
            value->setFlags(value->flags() & ~Qt::ItemIsEditable);
        }
        name->setFlags(name->flags() & ~Qt::ItemIsEditable);
        auto* scope = new QTableWidgetItem(property.value(QStringLiteral("scope")).toInt() == 1
                                               ? QStringLiteral("Persistable")
                                               : QStringLiteral("Session/output"));
        scope->setFlags(scope->flags() & ~Qt::ItemIsEditable);
        Properties_->setItem(row, 0, name);
        Properties_->setItem(row, 1, value);
        Properties_->setItem(row, 2, scope);
    }
}

} // namespace ludus::editor
