// Rendering layouts in the native and browser shells: View > Rendering Workspace and View > Rendering Layout, Focus
// Pane, floating documents and display recovery. See docs/development/editor-workspace.md#rendering-layouts and
// docs/architecture/editor-gui-systems.md#rendering-workspace-composition.
//
// Layout changes only rearrange registered views. They never save, build, change the current graph or World, move
// the camera or release a pin, and they wait for host text composition to finish.

#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/document_well.h"
#include "internal/editor_commands.h"
#include "internal/main_window.h"
#include "internal/render_graph_document.h"
#include "internal/renderer_workspace.h"
#include "internal/rendering_layouts.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QDir>
#include <QDockWidget>
#include <QFileInfo>
#include <QGuiApplication>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QStatusBar>
#include <QTimer>

namespace ludus::editor
{
namespace
{
constexpr QLatin1StringView RENDERING_LAYOUTS_FILE{"rendering-layouts.json"};
constexpr QLatin1StringView RENDERING_CHOICE_PROPERTY{"renderingChoice"};
/// World material editors whose focus suggests Material Authoring.
constexpr QLatin1StringView MATERIAL_DOCUMENT_NAME{"worldMaterialDocument"};
constexpr QLatin1StringView MATERIAL_SECTION_NAME{"worldMaterial"};
constexpr foundation::int32 STATUS_MILLISECONDS = 10000;
/// QMainWindow state version of the in-session dock snapshot Previous Layout returns to; never persisted.
constexpr foundation::int32 RENDERING_SNAPSHOT_VERSION = 1;

/// The tool windows rendering layouts manage: every one a preset or a narrow host shows or hides.
QStringList GetManagedRenderingTools()
{
    return {
        QString(PROPERTIES_TOOL),
        QString(LIVE_INSPECTOR_TOOL),
        QString(WORLD_LISTS_TOOL),
        QString(PROJECT_EXPLORER_TOOL),
        QString(CONTENT_TOOL),
        QString(RENDER_PREVIEW_TOOL),
        QString(SHADER_EXPLORER_TOOL),
        QString(ALGORITHM_LIBRARY_TOOL),
        QString(SHADER_USAGES_TOOL),
        QString(TIMING_TOOL),
        QString(PROFILING_TOOL),
    };
}

/// True when state names view in one of its groups.
bool NamesView(const QJsonObject& state, const QString& view)
{
    for (const QJsonValueConstRef group : state.value(QStringLiteral("groups")).toArray())
    {
        if (group.toObject().value(QStringLiteral("documents")).toArray().contains(view) == true)
        {
            return true;
        }
    }
    return false;
}

/// state with every open view it does not name kept as a background tab of host's group, so a layout hides no
/// document the user had open.
QJsonObject KeepOpenDocuments(const QJsonObject& state, const QStringList& openViews, const QString& host)
{
    QJsonArray groups = state.value(QStringLiteral("groups")).toArray();
    if (groups.isEmpty() == true)
    {
        return state;
    }
    qsizetype target = 0;
    for (qsizetype i = 0; i < groups.size(); ++i)
    {
        if (groups.at(i).toObject().value(QStringLiteral("documents")).toArray().contains(host) == true)
        {
            target = i;
        }
    }
    QJsonObject group = groups.at(target).toObject();
    QJsonArray documents = group.value(QStringLiteral("documents")).toArray();
    for (const QString& view : openViews)
    {
        if (NamesView(state, view) == false)
        {
            documents.append(view);
        }
    }
    group.insert(QStringLiteral("documents"), documents);
    groups.replace(target, group);
    QJsonObject kept = state;
    kept.insert(QStringLiteral("groups"), groups);
    return kept;
}
} // namespace

QString MainWindow::getRenderingLayoutsFile() const
{
    return WorkspaceSettingsFile_.isEmpty() == true
               ? QString()
               : QFileInfo(WorkspaceSettingsFile_).dir().filePath(QString(RENDERING_LAYOUTS_FILE));
}

void MainWindow::loadSavedRenderingLayouts()
{
    QString problem;
    if (mRenderingLibrary.Load(getRenderingLayoutsFile(), problem) == false)
    {
        statusBar()->showMessage(problem, STATUS_MILLISECONDS);
    }
    renderRenderingLayoutMenu();
}

RenderingLayoutViews MainWindow::getRenderingViews() const
{
    return
    {
        .Graph = Renderer_->objectName(),
        .Code = mCodeArea->objectName(),
        .World = World_->objectName(),
    };
}

RenderingLayoutCapabilities MainWindow::getRenderingCapabilities() const
{
#if defined(Q_OS_WASM)
    return { .CanFloatWindows = false, .CanBuildPreview = false, .CanCaptureGpu = false };
#else
    return { .CanFloatWindows = true, .CanBuildPreview = true, .CanCaptureGpu = true };
#endif
}

RenderingEntry MainWindow::getRenderingEntry() const
{
    const QWidget* focusOrNull = QApplication::focusWidget();
    const auto isInDock = [focusOrNull](const QDockWidget* dockOrNull) {
        return focusOrNull != nullptr && dockOrNull != nullptr && dockOrNull->isAncestorOf(focusOrNull) == true;
    };
    const auto isInMaterialEditor = [focusOrNull]() {
        for (const QWidget* widgetOrNull = focusOrNull; widgetOrNull != nullptr;
             widgetOrNull = widgetOrNull->parentWidget())
        {
            if (widgetOrNull->objectName() == MATERIAL_DOCUMENT_NAME ||
                widgetOrNull->objectName() == MATERIAL_SECTION_NAME)
            {
                return true;
            }
        }
        return false;
    };
    const QWidget* activeOrNull = mDocuments->GetActiveDocumentOrNull();
    return
    {
        .IsCodeActive = activeOrNull == mCodeArea && isEditablePackageCodeActive() == true,
        .IsGraphActive = activeOrNull == Renderer_,
        .IsWorldActive = activeOrNull == World_,
        .IsEditingMaterial = isInMaterialEditor(),
        .IsInspectingResource = isInDock(mRenderPreviewDock),
        .IsProfiling = isInDock(mProfilingDock) == true || isInDock(TimingDock_) == true,
    };
}

bool MainWindow::isRenderingChoiceShown(const QString& choice) const
{
    RenderingPreset preset = RenderingPreset::PipelineDevelopment;
    QString name;
    if (TryGetChoicePreset(choice, preset) == false)
    {
        const RenderingLayout* savedOrNull =
            TryGetChoiceSavedName(choice, name) == true ? mRenderingLibrary.FindOrNull(name) : nullptr;
        if (savedOrNull == nullptr)
        {
            return false;
        }
        // A saved layout is shown while every view it names is current.
        const RenderingLayoutViews views = getRenderingViews();
        const bool isGraphShown =
            NamesView(savedOrNull->Documents, views.Graph) == false || mDocuments->IsDocumentCurrent(Renderer_) == true;
        const bool isCodeShown =
            NamesView(savedOrNull->Documents, views.Code) == false || mDocuments->IsDocumentCurrent(mCodeArea) == true;
        const bool isWorldShown =
            NamesView(savedOrNull->Documents, views.World) == false || mDocuments->IsDocumentCurrent(World_) == true;
        return isGraphShown == true && isCodeShown == true && isWorldShown == true;
    }
    const bool isWorldCurrent = mDocuments->IsDocumentCurrent(World_);
    const bool isGraphCurrent = mDocuments->IsDocumentCurrent(Renderer_);
    const bool isCodeCurrent =
        mDocuments->IsDocumentCurrent(mCodeArea) == true && Renderer_->IsGraphCodeActive() == true;
    switch (preset)
    {
        case RenderingPreset::MaterialAuthoring:
            return isWorldCurrent;
        case RenderingPreset::ShaderDevelopment:
            return isWorldCurrent == true && isCodeCurrent == true;
        case RenderingPreset::PipelineDevelopment:
            return isWorldCurrent == true && isCodeCurrent == true && isGraphCurrent == true;
        case RenderingPreset::GraphComposition:
        case RenderingPreset::GraphicsDebugging:
        case RenderingPreset::PerformanceAnalysis:
            return isWorldCurrent == true && isGraphCurrent == true;
    }
    return false;
}

void MainWindow::buildRenderingLayoutMenu(QMenu* viewMenu)
{
    mRenderingLayoutMenuOrNull = viewMenu->addMenu(QStringLiteral("Rendering &Layout"));
    mRenderingLayoutMenuOrNull->setObjectName(QStringLiteral("renderingLayoutMenu"));
    QActionGroup* choices = new QActionGroup(mRenderingLayoutMenuOrNull);
    choices->setExclusive(true);
    for (const RenderingPreset preset : GetRenderingPresets())
    {
        const RenderingPresetInfo& info = GetRenderingPresetInfo(preset);
        QAction* action = mRenderingLayoutMenuOrNull->addAction(QString(info.Title));
        action->setObjectName(QStringLiteral("view.renderingLayout.") + QString(info.Id));
        action->setToolTip(QString(info.Help));
        action->setStatusTip(QString(info.Help));
        action->setCheckable(true);
        action->setActionGroup(choices);
        action->setProperty(RENDERING_CHOICE_PROPERTY.data(), MakePresetChoice(preset));
        connect(action, &QAction::triggered, this, [this, preset]() {
            static_cast<void>(applyRenderingChoice(MakePresetChoice(preset), false, false));
        });
    }
    mRenderingLayoutMenuOrNull->addSeparator()->setObjectName(QStringLiteral("renderingSavedLayoutsSeparator"));
    mRenderingLayoutMenuOrNull->addSeparator();
    mRenderingLayoutMenuOrNull->addAction(mSaveRenderingLayoutAction);
    mRenderingLayoutMenuOrNull->addAction(mRestoreRenderingPresetAction);
    mRenderingLayoutMenuOrNull->addAction(mPreviousRenderingLayoutAction);
    QMenu* deleteMenu = mRenderingLayoutMenuOrNull->addMenu(QStringLiteral("&Delete Saved Layout"));
    deleteMenu->setObjectName(QStringLiteral("renderingDeleteLayoutMenu"));
    mRenderingLayoutMenuOrNull->addSeparator();
    mRenderingLayoutMenuOrNull->addAction(mFocusPaneAction);
    mRenderingLayoutMenuOrNull->addAction(mFloatDocumentAction);
    mRenderingLayoutMenuOrNull->addAction(mDockDocumentAction);
    connect(mSaveRenderingLayoutAction, &QAction::triggered, this, &MainWindow::saveRenderingLayoutAs);
    connect(mRestoreRenderingPresetAction, &QAction::triggered, this, &MainWindow::restoreRenderingPreset);
    connect(mPreviousRenderingLayoutAction, &QAction::triggered, this, &MainWindow::showPreviousRenderingLayout);
    connect(mFocusPaneAction, &QAction::triggered, this, [this](bool isChecked) {
        if (mDocuments->SetPaneFocused(isChecked) == false && isChecked == true)
        {
            statusBar()->showMessage(QStringLiteral("Focus Pane needs at least two docked panes. Split a document or "
                                                    "choose a rendering layout first."),
                                     STATUS_MILLISECONDS);
        }
        syncRenderingWindowActions();
    });
    connect(mFloatDocumentAction, &QAction::triggered, this, [this]() {
        if (mDocuments->FloatActiveDocument() == false)
        {
            statusBar()->showMessage(mFloatDocumentAction->toolTip(), STATUS_MILLISECONDS);
        }
        syncRenderingWindowActions();
    });
    connect(mDockDocumentAction, &QAction::triggered, this, [this]() {
        static_cast<void>(mDocuments->DockActiveDocument());
        syncRenderingWindowActions();
    });
    connect(mRenderingLayoutMenuOrNull, &QMenu::aboutToShow, this, [this]() {
        renderRenderingLayoutMenu();
        syncRenderingWindowActions();
    });
    connect(mDocuments, &DocumentWell::LayoutChanged, this, &MainWindow::syncRenderingWindowActions);
    connect(mDocuments, &DocumentWell::ActiveDocumentChanged, this, &MainWindow::syncRenderingWindowActions);
    connect(mDocuments, &DocumentWell::FloatingWindowCreated, this, [this](QWidget* floatingWindow) {
        // Shell shortcuts (Save, Undo, Close Document, ...) keep working in a floating document.
        for (QAction* action : findChildren<QAction*>())
        {
            if (action->shortcut().isEmpty() == false)
            {
                floatingWindow->addAction(action);
            }
        }
    });
    connect(mTextComposition, &TextCompositionWatch::CompositionFinished, this, [this]() {
        if (mPendingRenderingChoice.isEmpty() == false)
        {
            // Let the host deliver the commit to the editor before anything moves.
            QTimer::singleShot(0, this, [this]() {
                const QString choice = mPendingRenderingChoice;
                mPendingRenderingChoice.clear();
                if (choice.isEmpty() == false)
                {
                    static_cast<void>(applyRenderingChoice(choice, mIsPendingRenderingOriginal, false));
                }
            });
        }
    });
    connect(qApp, &QGuiApplication::screenRemoved, this, [this]() {
        QTimer::singleShot(0, this, &MainWindow::recoverOffscreenWindows);
    });
    mDocuments->SetDocumentFloatable(World_, false);
    mDocuments->SetFloatingAvailable(getRenderingCapabilities().CanFloatWindows);
    renderRenderingLayoutMenu();
    syncRenderingWindowActions();
}

void MainWindow::renderRenderingLayoutMenu()
{
    if (mRenderingLayoutMenuOrNull == nullptr)
    {
        return;
    }
    const QString& choice = mRenderingSession.GetChoice();
    const bool hasProject = mDocuments->IsDocumentAvailable(World_) == true;
    QAction* separator =
        mRenderingLayoutMenuOrNull->findChild<QAction*>(QStringLiteral("renderingSavedLayoutsSeparator"));
    QMenu* deleteMenu = mRenderingLayoutMenuOrNull->findChild<QMenu*>(QStringLiteral("renderingDeleteLayoutMenu"));
    QActionGroup* choicesOrNull = nullptr;
    for (QAction* action : mRenderingLayoutMenuOrNull->actions())
    {
        if (action->property("savedRenderingLayout").isValid() == true)
        {
            mRenderingLayoutMenuOrNull->removeAction(action);
            action->deleteLater();
            continue;
        }
        if (action->property(RENDERING_CHOICE_PROPERTY.data()).isValid() == true)
        {
            choicesOrNull = action->actionGroup();
            action->setEnabled(hasProject);
            action->setChecked(action->property(RENDERING_CHOICE_PROPERTY.data()).toString() == choice);
        }
    }
    // Deferred deletion: an entry may be rebuilt from within its own triggered signal.
    for (QAction* action : deleteMenu->actions())
    {
        deleteMenu->removeAction(action);
        action->deleteLater();
    }
    for (const RenderingLayout& layout : mRenderingLibrary.GetLayouts())
    {
        QString title = layout.Name;
        title.replace(QStringLiteral("&"), QStringLiteral("&&"));
        QAction* action = new QAction(title, mRenderingLayoutMenuOrNull);
        action->setObjectName(QStringLiteral("view.savedRenderingLayout"));
        action->setProperty("savedRenderingLayout", layout.Name);
        action->setProperty(RENDERING_CHOICE_PROPERTY.data(), MakeSavedChoice(layout.Name));
        action->setToolTip(QStringLiteral("Saved from %1.").arg(QString(GetRenderingPresetInfo(layout.Preset).Title)));
        action->setCheckable(true);
        action->setEnabled(hasProject);
        action->setActionGroup(choicesOrNull);
        action->setChecked(MakeSavedChoice(layout.Name) == choice);
        mRenderingLayoutMenuOrNull->insertAction(separator, action);
        const QString name = layout.Name;
        connect(action, &QAction::triggered, this, [this, name]() {
            static_cast<void>(applyRenderingChoice(MakeSavedChoice(name), false, false));
        });
        QAction* remove = new QAction(title, deleteMenu);
        deleteMenu->addAction(remove);
        remove->setObjectName(QStringLiteral("view.deleteSavedRenderingLayout"));
        connect(remove, &QAction::triggered, this, [this, name]() { deleteSavedRenderingLayout(name); });
    }
    deleteMenu->setEnabled(mRenderingLibrary.GetLayouts().isEmpty() == false);
    mSaveRenderingLayoutAction->setEnabled(hasProject);
    mRestoreRenderingPresetAction->setEnabled(hasProject == true && choice.isEmpty() == false);
    mPreviousRenderingLayoutAction->setEnabled(hasProject == true && mHasPreviousRendering == true);
}

void MainWindow::syncRenderingWindowActions()
{
    const RenderingLayoutCapabilities capabilities = getRenderingCapabilities();
    const QWidget* activeOrNull = mDocuments->GetActiveDocumentOrNull();
    const bool isFloating = activeOrNull != nullptr && mDocuments->IsDocumentFloating(activeOrNull) == true;
    mFloatDocumentAction->setEnabled(mDocuments->CanFloatActiveDocument());
    // A disabled command still explains itself in its tool tip and the command palette.
    mFloatDocumentAction->setToolTip(
        capabilities.CanFloatWindows == false
            ? QStringLiteral(
                  "Floating windows are unavailable in the browser editor. Use Focus Pane to enlarge a pane.")
        : activeOrNull == World_
            ? QStringLiteral("The live World stays in the main window, where its viewport keeps its render device. Use "
                             "Focus Pane to enlarge it.")
        : activeOrNull == nullptr ? QStringLiteral("Open a document to float it.")
        : isFloating == true      ? QStringLiteral("This document already floats. Use Dock Document to return it.")
        : mDocuments->GetGroupCount() >= MAX_DOCUMENT_GROUPS
            ? QStringLiteral("Four document groups are open. Merge or dock one before floating another.")
            : QString::fromUtf8(WINDOW_FLOAT_DOCUMENT_COMMAND.Help));
    mDockDocumentAction->setEnabled(isFloating);
    const QSignalBlocker blocker(mFocusPaneAction);
    mFocusPaneAction->setChecked(mDocuments->IsPaneFocused());
}

RenderingLayout MainWindow::captureRenderingLayout(const QString& name, RenderingPreset preset) const
{
    RenderingLayout layout;
    layout.Name = name;
    layout.Preset = preset;
    layout.Documents = mDocuments->SaveState();
    for (const QString& tool : GetManagedRenderingTools())
    {
        const QDockWidget* dockOrNull = findChild<QDockWidget*>(tool, Qt::FindDirectChildrenOnly);
        // A detached tool window stays where the user put it; layouts arrange docked ones only.
        if (dockOrNull == nullptr || dockOrNull->isFloating() == true)
        {
            continue;
        }
        (dockOrNull->isHidden() == true ? layout.HiddenTools : layout.ShownTools).append(tool);
    }
    return layout;
}

RenderingLayoutSession MainWindow::getRenderingSessionToSave() const
{
    RenderingLayoutSession session = mRenderingSession;
    const QString& choice = mRenderingSession.GetChoice();
    RenderingPreset preset = RenderingPreset::PipelineDevelopment;
    QString name;
    if (choice.isEmpty() == false && isRenderingChoiceShown(choice) == true && mDocuments->IsPaneFocused() == false &&
        mIsViewportFocused == false)
    {
        if (TryGetChoicePreset(choice, preset) == true)
        {
            session.SetArrangement(choice,
                                   captureRenderingLayout(QString(GetRenderingPresetInfo(preset).Title), preset));
        }
        else if (TryGetChoiceSavedName(choice, name) == true && mRenderingLibrary.FindOrNull(name) != nullptr)
        {
            session.SetArrangement(choice, captureRenderingLayout(name, mRenderingLibrary.FindOrNull(name)->Preset));
        }
    }
    return session;
}

MainWindow::RenderingSnapshot MainWindow::captureRenderingSnapshot() const
{
    return
    {
        .Documents = mDocuments->SaveState(),
        .Tools = saveState(RENDERING_SNAPSHOT_VERSION),
        .Choice = mRenderingSession.GetChoice(),
        .FocusOrNull = QApplication::focusWidget(),
    };
}

bool MainWindow::restoreRenderingSnapshot(const RenderingSnapshot& snapshot)
{
    if (mDocuments->RestoreState(snapshot.Documents) == false)
    {
        return false;
    }
    static_cast<void>(restoreState(snapshot.Tools, RENDERING_SNAPSHOT_VERSION));
    mRenderingSession.SetChoice(snapshot.Choice);
    if (snapshot.FocusOrNull.isNull() == false && snapshot.FocusOrNull->isVisible() == true)
    {
        snapshot.FocusOrNull->setFocus(Qt::OtherFocusReason);
    }
    updateContextStrip();
    renderRenderingLayoutMenu();
    return true;
}

bool MainWindow::resolveRenderingChoice(const QString& choice,
                                        bool shouldUseOriginal,
                                        RenderingLayout& outLayout,
                                        RenderingLayout& outFallback,
                                        QStringList& outNotes) const
{
    RenderingPreset preset = RenderingPreset::PipelineDevelopment;
    QString name;
    const RenderingLayout* rememberedOrNull =
        shouldUseOriginal == true ? nullptr : mRenderingSession.FindArrangementOrNull(choice);
    // Size layouts for the document area the window gives them, without tool windows that may hide.
    const QSize host = size();
    if (TryGetChoicePreset(choice, preset) == true)
    {
        outFallback =
            MakeRenderingPresetLayout(preset, getRenderingViews(), host, getRenderingCapabilities(), outNotes);
        outLayout = rememberedOrNull != nullptr ? *rememberedOrNull : outFallback;
        return true;
    }
    const RenderingLayout* savedOrNull =
        TryGetChoiceSavedName(choice, name) == true ? mRenderingLibrary.FindOrNull(name) : nullptr;
    if (savedOrNull == nullptr)
    {
        return false;
    }
    QStringList ignored;
    outFallback =
        MakeRenderingPresetLayout(savedOrNull->Preset, getRenderingViews(), host, getRenderingCapabilities(), ignored);
    outLayout = rememberedOrNull != nullptr ? *rememberedOrNull : *savedOrNull;
    return true;
}

bool MainWindow::prepareRenderingViews(const RenderingLayout& layout, QString& outProblem)
{
    const RenderingLayoutViews views = getRenderingViews();
    const bool shouldShowGraph = NamesView(layout.Documents, views.Graph);
    const bool shouldShowCode = NamesView(layout.Documents, views.Code);
    const QString title = QString(GetRenderingPresetInfo(layout.Preset).Title);
    if ((shouldShowGraph == true || shouldShowCode == true) &&
        (Renderer_->GetDocument().IsLoaded() == false || mDocuments->IsDocumentAvailable(Renderer_) == false))
    {
        outProblem =
            QStringLiteral("%1 needs a render graph. Open one from Project Explorer, then choose %1 again.").arg(title);
        return false;
    }
    // Showing the package shader opens an existing source tab; it never creates a draft or starts a build.
    if (shouldShowCode == true && Renderer_->IsGraphCodeActive() == false && Renderer_->ShowCanvasAndShader() == false)
    {
        outProblem = QStringLiteral("%1 needs a package shader. Open a graph with a shader program, then choose %1 "
                                    "again.")
                         .arg(title);
        return false;
    }
    if (shouldShowCode == true && shouldShowGraph == true)
    {
        static_cast<void>(Renderer_->ShowCanvasAndShader());
    }
    return true;
}

void MainWindow::applyRenderingTools(const RenderingLayout& layout)
{
    for (const QString& tool : layout.HiddenTools)
    {
        QDockWidget* dockOrNull = findChild<QDockWidget*>(tool, Qt::FindDirectChildrenOnly);
        if (dockOrNull != nullptr && dockOrNull->isFloating() == false)
        {
            dockOrNull->hide();
        }
    }
    for (const QString& tool : layout.ShownTools)
    {
        QDockWidget* dockOrNull = findChild<QDockWidget*>(tool, Qt::FindDirectChildrenOnly);
        if (dockOrNull != nullptr && dockOrNull->isFloating() == false)
        {
            openToolWindow(dockOrNull);
        }
    }
    syncBottomPanelAction();
}

void MainWindow::focusRenderingLayout(RenderingPreset preset)
{
    CodeDocumentTab* tabOrNull = mCodeArea->GetActiveTabOrNull();
    if ((preset == RenderingPreset::PipelineDevelopment || preset == RenderingPreset::ShaderDevelopment) &&
        tabOrNull != nullptr && mDocuments->IsDocumentCurrent(mCodeArea) == true)
    {
        tabOrNull->GetEditor().setFocus(Qt::ShortcutFocusReason);
        return;
    }
    if (preset != RenderingPreset::MaterialAuthoring && mDocuments->IsDocumentCurrent(Renderer_) == true)
    {
        static_cast<void>(mDocuments->OpenDocument(Renderer_));
        Renderer_->FocusActiveView();
        return;
    }
    static_cast<void>(mDocuments->OpenDocument(World_));
}

bool MainWindow::applyRenderingChoice(const QString& choice, bool shouldUseOriginal, bool isSuggested)
{
    if (mDocuments->IsDocumentAvailable(World_) == false)
    {
        statusBar()->showMessage(QStringLiteral("Open a project to use rendering layouts."), STATUS_MILLISECONDS);
        renderRenderingLayoutMenu();
        return false;
    }
    if (mTextComposition->IsComposing() == true)
    {
        // Moving the composing editor would drop its preedit text; the layout follows once it is committed.
        mPendingRenderingChoice = choice;
        mIsPendingRenderingOriginal = shouldUseOriginal;
        statusBar()->showMessage(QStringLiteral("The layout changes when text composition finishes."),
                                 STATUS_MILLISECONDS);
        renderRenderingLayoutMenu();
        return false;
    }
    mPendingRenderingChoice.clear();
    if (shouldUseOriginal == false && choice == mRenderingSession.GetChoice() && isRenderingChoiceShown(choice) == true)
    {
        // Choosing the shown layout again keeps the user's splits.
        showRenderingWorkspace();
        return true;
    }
    RenderingLayout layout;
    RenderingLayout fallback;
    QStringList notes;
    if (resolveRenderingChoice(choice, shouldUseOriginal, layout, fallback, notes) == false)
    {
        statusBar()->showMessage(QStringLiteral("That saved layout no longer exists. Choose a preset instead."),
                                 STATUS_MILLISECONDS);
        renderRenderingLayoutMenu();
        return false;
    }
    QString problem;
    if (prepareRenderingViews(layout, problem) == false)
    {
        statusBar()->showMessage(problem, STATUS_MILLISECONDS);
        renderRenderingLayoutMenu();
        return false;
    }
    // Remember the arrangement being left, so returning to its choice restores the user's splits.
    const RenderingLayoutSession remembered = getRenderingSessionToSave();
    setViewportFocused(false);
    static_cast<void>(mDocuments->SetPaneFocused(false));
    const RenderingSnapshot previous = captureRenderingSnapshot();
    QStringList openViews;
    for (const QWidget* document : mDocuments->GetDocuments())
    {
        if (mDocuments->IsDocumentOpen(document) == true)
        {
            openViews.append(document->objectName());
        }
    }
    layout.Documents = KeepOpenDocuments(layout.Documents, openViews, World_->objectName());
    fallback.Documents = KeepOpenDocuments(fallback.Documents, openViews, World_->objectName());
    QStringList skipped;
    bool isApplied = mDocuments->RestoreState(layout.Documents, &skipped) == true &&
                     mDocuments->GetActiveDocumentOrNull() != nullptr;
    if (isApplied == false && layout.Documents != fallback.Documents)
    {
        // An invalid or empty remembered arrangement falls back to the layout's original one.
        notes.append(QStringLiteral("The remembered arrangement could not be used, so the original one is shown."));
        skipped.clear();
        isApplied = mDocuments->RestoreState(fallback.Documents, &skipped) == true &&
                    mDocuments->GetActiveDocumentOrNull() != nullptr;
        layout = foundation::Move(fallback);
    }
    if (isApplied == false)
    {
        static_cast<void>(restoreRenderingSnapshot(previous));
        statusBar()->showMessage(QStringLiteral("The layout could not be shown, so the previous arrangement was kept."),
                                 STATUS_MILLISECONDS);
        return false;
    }
    mRenderingSession = remembered;
    mRenderingSession.SetChoice(choice);
    mPreviousRendering = previous;
    mHasPreviousRendering = true;
    applyRenderingTools(layout);
    updateContextStrip();
    focusRenderingLayout(layout.Preset);
    renderRenderingLayoutMenu();
    syncRenderingWindowActions();
    QStringList message{
        isSuggested == true
            ? QStringLiteral("%1 suggested. Choose another in View > Rendering Layout; this project remembers it.")
                  .arg(layout.Name)
            : QStringLiteral("%1 layout.").arg(layout.Name),
    };
    message.append(notes);
    message.append(skipped);
    statusBar()->showMessage(message.join(QLatin1Char(' ')), STATUS_MILLISECONDS);
    return true;
}

void MainWindow::showRenderingWorkspace()
{
    setViewportFocused(false);
    const QString& choice = mRenderingSession.GetChoice();
    RenderingPreset preset = RenderingPreset::PipelineDevelopment;
    if (choice.isEmpty() == false && isRenderingChoiceShown(choice) == true)
    {
        // Already arranged: entering again only focuses the working view, never resets the split.
        QString name;
        if (TryGetChoicePreset(choice, preset) == false && TryGetChoiceSavedName(choice, name) == true &&
            mRenderingLibrary.FindOrNull(name) != nullptr)
        {
            preset = mRenderingLibrary.FindOrNull(name)->Preset;
        }
        focusRenderingLayout(preset);
        updateContextStrip();
        return;
    }
    if (choice.isEmpty() == false && applyRenderingChoice(choice, false, false) == true)
    {
        return;
    }
    static_cast<void>(applyRenderingChoice(MakePresetChoice(SuggestRenderingPreset(getRenderingEntry())), false, true));
}

void MainWindow::showPreviousRenderingLayout()
{
    if (mHasPreviousRendering == false)
    {
        return;
    }
    static_cast<void>(mDocuments->SetPaneFocused(false));
    const RenderingSnapshot current = captureRenderingSnapshot();
    const RenderingSnapshot previous = mPreviousRendering;
    if (restoreRenderingSnapshot(previous) == false)
    {
        statusBar()->showMessage(QStringLiteral("The previous arrangement is no longer available."),
                                 STATUS_MILLISECONDS);
        mHasPreviousRendering = false;
        renderRenderingLayoutMenu();
        return;
    }
    // Previous Layout again returns here.
    mPreviousRendering = current;
    statusBar()->showMessage(QStringLiteral("Returned to the previous arrangement."), STATUS_MILLISECONDS);
}

void MainWindow::restoreRenderingPreset()
{
    const QString choice = mRenderingSession.GetChoice();
    if (choice.isEmpty() == true)
    {
        return;
    }
    // Resetting the arrangement is not discarding an edit: drafts, history and pins are untouched.
    mRenderingSession.ForgetArrangement(choice);
    if (applyRenderingChoice(choice, true, false) == true)
    {
        mRenderingSession.ForgetArrangement(choice);
    }
}

void MainWindow::saveRenderingLayoutAs()
{
    RenderingPreset preset = RenderingPreset::PipelineDevelopment;
    QString currentName;
    const QString& choice = mRenderingSession.GetChoice();
    if (TryGetChoicePreset(choice, preset) == false && TryGetChoiceSavedName(choice, currentName) == true &&
        mRenderingLibrary.FindOrNull(currentName) != nullptr)
    {
        preset = mRenderingLibrary.FindOrNull(currentName)->Preset;
    }
    QInputDialog dialog(this);
    dialog.setObjectName(QStringLiteral("saveRenderingLayoutDialog"));
    dialog.setWindowTitle(QStringLiteral("Save Layout As"));
    dialog.setLabelText(QStringLiteral("Layout &name:"));
    dialog.setTextValue(currentName.isEmpty() == false
                            ? currentName
                            : QStringLiteral("My %1").arg(QString(GetRenderingPresetInfo(preset).Title)));
    if (QLineEdit* fieldOrNull = dialog.findChild<QLineEdit*>(); fieldOrNull != nullptr)
    {
        fieldOrNull->setMaxLength(static_cast<int>(MAX_RENDERING_LAYOUT_NAME_LENGTH));
    }
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    const QString name = dialog.textValue().trimmed();
    if (mRenderingLibrary.FindOrNull(name) != nullptr)
    {
        QMessageBox confirm(QMessageBox::Question,
                            QStringLiteral("Replace Saved Layout"),
                            QStringLiteral("A layout named \"%1\" is already saved. Replace its arrangement with the "
                                           "current one?")
                                .arg(name),
                            QMessageBox::NoButton,
                            this);
        confirm.setObjectName(QStringLiteral("replaceRenderingLayoutDialog"));
        QPushButton* replace = confirm.addButton(QStringLiteral("&Replace"), QMessageBox::AcceptRole);
        QPushButton* cancel = confirm.addButton(QMessageBox::Cancel);
        confirm.setDefaultButton(cancel);
        confirm.exec();
        if (confirm.clickedButton() != replace)
        {
            return;
        }
    }
    static_cast<void>(mDocuments->SetPaneFocused(false));
    const RenderingLayout layout = captureRenderingLayout(name, preset);
    RenderingLayoutLibrary updated = mRenderingLibrary;
    switch (updated.Put(layout))
    {
        case RenderingLayoutLibrary::PutResult::InvalidName:
            statusBar()->showMessage(QStringLiteral("Enter a name of 1 to %1 characters without leading or trailing "
                                                    "spaces.")
                                         .arg(MAX_RENDERING_LAYOUT_NAME_LENGTH),
                                     STATUS_MILLISECONDS);
            return;
        case RenderingLayoutLibrary::PutResult::Full:
            statusBar()->showMessage(
                QStringLiteral("%1 layouts are saved. Delete one in View > Rendering Layout > Delete "
                               "Saved Layout, then save again.")
                    .arg(MAX_SAVED_RENDERING_LAYOUTS),
                STATUS_MILLISECONDS);
            return;
        case RenderingLayoutLibrary::PutResult::Added:
        case RenderingLayoutLibrary::PutResult::Replaced:
            break;
    }
    QString problem;
    if (updated.Save(getRenderingLayoutsFile(), problem) == false)
    {
        statusBar()->showMessage(problem, STATUS_MILLISECONDS);
        return;
    }
    mRenderingLibrary = foundation::Move(updated);
    mRenderingSession.ForgetArrangement(MakeSavedChoice(name));
    mRenderingSession.SetChoice(MakeSavedChoice(name));
    renderRenderingLayoutMenu();
    statusBar()->showMessage(QStringLiteral("Saved layout \"%1\".").arg(name), STATUS_MILLISECONDS);
}

void MainWindow::deleteSavedRenderingLayout(const QString& name)
{
    QMessageBox confirm(QMessageBox::Question,
                        QStringLiteral("Delete Saved Layout"),
                        QStringLiteral("Delete the saved layout \"%1\"? The current arrangement and every document "
                                       "stay as they are.")
                            .arg(name),
                        QMessageBox::NoButton,
                        this);
    confirm.setObjectName(QStringLiteral("deleteRenderingLayoutDialog"));
    QPushButton* remove = confirm.addButton(QStringLiteral("&Delete"), QMessageBox::DestructiveRole);
    QPushButton* cancel = confirm.addButton(QMessageBox::Cancel);
    confirm.setDefaultButton(cancel);
    confirm.exec();
    if (confirm.clickedButton() != remove)
    {
        return;
    }
    RenderingLayoutLibrary updated = mRenderingLibrary;
    static_cast<void>(updated.Remove(name));
    QString problem;
    if (updated.Save(getRenderingLayoutsFile(), problem) == false)
    {
        statusBar()->showMessage(problem, STATUS_MILLISECONDS);
        return;
    }
    mRenderingLibrary = foundation::Move(updated);
    mRenderingSession.ForgetArrangement(MakeSavedChoice(name));
    if (mRenderingSession.GetChoice() == MakeSavedChoice(name))
    {
        mRenderingSession.SetChoice(QString());
    }
    renderRenderingLayoutMenu();
}

void MainWindow::recoverOffscreenWindows()
{
    foundation::int32 moved = mDocuments->RecoverOffscreenWindows();
    QList<QWidget*> windows{this};
    for (QDockWidget* dock : findChildren<QDockWidget*>(Qt::FindDirectChildrenOnly))
    {
        if (dock->isFloating() == true && dock->isHidden() == false)
        {
            windows.append(dock);
        }
    }
    for (QWidget* window : windows)
    {
        const QRect fitted = FitWindowOnScreen(window->frameGeometry());
        if (fitted != window->frameGeometry())
        {
            window->resize(fitted.size().boundedTo(window->size()));
            window->move(fitted.topLeft());
            ++moved;
        }
    }
    if (moved > 0)
    {
        statusBar()->showMessage(
            QStringLiteral("Moved %1 window(s) from a disconnected display to the primary display.").arg(moved),
            STATUS_MILLISECONDS);
    }
}
} // namespace ludus::editor
