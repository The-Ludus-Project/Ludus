#pragma once

// MainWindow: renders controller state and emits actions. It owns no second
// project settings model and starts no processes (design.md sections 3, 5).
//
// The shell follows Visual Studio's layout: a central DocumentWell holds document
// views (World, render graph, scripts, project settings, audio, configuration) in
// tab groups, and tool windows (Project Explorer, Properties, Error List, Output,
// Content, Render Preview, Live Inspector, Timing) are dockable, tabbable
// QDockWidgets. Commands are QActions shared by menus, toolbars and shortcuts; Save
// and Undo follow the active document, and Tools > Options edits editor preferences.
// See docs/development/editor-workspace.md#workspace-layout.
//
// Private editor header (not installed). Uses standard Qt layouts/controls only.
// While synchronizing fields from state it blocks edit signals (QSignalBlocker)
// so rendering never dispatches new edits. Field edits are accepted before Save
// or an identity change can overtake them.

#include "internal/code_keymap.h"
#include "internal/controller.h"
#include "internal/rendering_layouts.h"
#include "internal/target_platforms.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QJsonObject>
#include <QMainWindow>
#include <QMetaObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QTemporaryDir>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QComboBox;
class QDockWidget;
class QLabel;
class QLineEdit;
class QListWidget;
class QMenu;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QAction;
class QScrollArea;
class QStackedWidget;
class QTableWidget;
class QToolBar;
class QToolButton;
QT_END_NAMESPACE

namespace ludus::editor
{

class AudioWorkspace;
class CodeAreaSearchScope;
class CodeEditorArea;
class CodeStatusBar;
class SearchToolWindow;
class CodeReferencesWindow;
class RenderGraphShaderTargetWindow;
class RenderGraphShaderUsagesWindow;
class RenderGraphProviderLibraryWindow;
class RenderGraphShaderExplorerWindow;
class ContentWorldUsagesWindow;
class ConfigurationWorkspace;
class EditHistoryPanel;
struct EditHistoryState;
class UndoFeedbackToast;
class ContentWorkspace;
class WorldReferenceService;
class DocumentWell;
class ErrorList;
class StatusActivityBar;
class StatusReadinessIndicator;
class NoticeBanner;
class ProjectExplorer;
struct ErrorListEntry;
enum class ProjectItemKind : foundation::uint8;
enum class ProjectItemAction : foundation::uint8;
class ScriptWorkspace;
class StateView;
class RendererWorkspace;
class ProjectRenderingSettings;
class RenderCallbackPanel;
class GraphBindingsDocument;
class WorldDataDocument;
class WorldDocumentData;
class WorldDocumentScreens;
class GraphBindingsSettings;
struct GraphBindingScope;
enum class WorldGraphBindingCommand : foundation::uint8;
class SettingsColumn;
class ShaderFileFormatting;
class StatusChip;
class TimingPanel;
class ProfilingPanel;
class WorldWorkspace;
struct PlayStartSettings;
struct SpawnFooting;
enum class PlayMode : foundation::uint8;
enum class PlayProgressStage : foundation::uint8;
class PlayProgressNotice;
class PlayOnDeviceDialog;
struct PlayOnDeviceSnapshot;
class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(EditorController* controller,
                        QWidget* parent = nullptr,
                        const QString& workspaceSettingsFile = {});
    ~MainWindow() override;

    /// Whether the accepted window close should relaunch the Editor.
    [[nodiscard]] bool ShouldRestart() const noexcept;

    /// Central document well; documents open, close and regroup through it.
    [[nodiscard]] DocumentWell& GetDocumentWell() noexcept
    {
        return *mDocuments;
    }

protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool event(QEvent* event) override;

private Q_SLOTS:
    void OnStateChanged();
    void OnOpenRequested();
    void OnSaveRequested();
    void OnUndoRequested();
    void OnRedoRequested();
    void OnReloadRequested();
    void OnFieldEdited();
    void OnAddArgument();
    void OnRemoveArgument();
    void OnCopyJobDetails();
    void OnSetupProject();
    void offerProjectUpdate();
    void OnDebuggerSetupRequested();
    /// Explain a Play that stopped because the World's bound render graph cannot play, and offer a one-run Engine
    /// Raster Play when the World allows it or the World's bindings for repair (main_window_play.cpp).
    void onWorldGraphUnavailable(const QString& world, QStringView graph, const QString& message);
    /// Ask before moving the project's CI pin to this editor's engine (main_window_ci_pin.cpp).
    void OnCiPinOffered(const CiPinOffer& offer);
    void OnCiPinFinished(bool isSuccessful, const QString& text);
    /// Ask before building this editor's Release engine, then package again (main_window_release_engine.cpp).
    void onReleaseEngineOffered(const QString& profile, const QString& version);
    void OnNewProject();
    void OnCloseProject();
    void ShowShortcuts();
    void showCommandPalette(bool isEnabledOnly);
    void OnSetupRelease();
    void OnPackageRelease();

private:
    void packageWorldRelease(const QString& version, const QString& sdk);
    void finishWorldReleaseSave(const QString& version,
                                const QString& sdk,
                                const QString& expectedWorld,
                                foundation::uint64 projectEpoch);

    enum class LaunchAction : foundation::uint8
    {
        Run,
        RunWithoutWindow,
        Play,
        Debug,
        BuiltInWorld,
    };
    void launchAfterPreview(LaunchAction action,
                            const QString& debugger = {},
                            bool shouldSetUpDebugger = false,
                            const QString& hostedWindowAddress = {},
                            const ToolLaunch& worldLaunch = {});
    /// Stop: a game playing in the viewport first gets a window close, then the supervisor's stop.
    void stopRun();
    /// Send the viewport close / supervisor stop request for the currently active Play session without touching
    /// pending Restart or Play With Latest Edits transitions.
    void stopActivePlaySession();
    /// Restart the active built-in Play session from the exact accepted snapshot.
    void restartBuiltInPlay();
    /// Prepare a replacement snapshot from the latest applied World edits without stopping the active session.
    void playWithLatestEdits();
    /// Cancel any in-flight Play With Latest Edits replacement preparation and discard its candidate snapshot.
    void cancelPlayReplacement();
    /// Wait for the active Play session to finish stopping, then launch mAcceptedPlay with reuse_snapshot.
    void transitionToAcceptedPlay(foundation::uint64 generation);
    /// Launch the already-prepared mAcceptedPlay snapshot with reuse_snapshot.
    void launchAcceptedPlaySnapshot();
    /// Prompt for a save path for a never-saved World, then save and start built-in Play.
    void promptSavePathAndPlay(PlayMode mode, const QString& spawn, bool shouldWaitForViewport);
    /// True when the project has a custom GameHost game (`ludus.play.json`); its Live Play keeps the Play action.
    [[nodiscard]] bool hasCustomGamePlay() const;
    /// True when this editor can start the built-in first-person player for the open project now.
    [[nodiscard]] bool canPlayBuiltInWorld() const;
    /// The Play action without a custom game: play the saved Play start, or open Set Up Play to make one.
    void playProject();
    /// Open Set Up Play (shouldPlay) or Play Settings and act on how it closed.
    /// @param notice Why the saved Play start could not be used, shown above the choices; may be empty.
    void runPlaySetup(bool shouldPlay, const QString& notice);
    /// Open the Starting World if needed and play it from the saved spawn.
    /// @return False with outProblem when the saved start no longer matches the project (Set Up Play then
    /// explains it); true when the game was requested or the author cancelled a confirmation.
    /// Open the World named by the saved Play start, if the project has a readable one.
    void openStartingWorld();
    [[nodiscard]] bool playFromStart(const PlayStartSettings& settings, QString& outProblem);
    /// Play the open World, asking for a spawn when the selection and World do not determine one.
    void playOpenWorld(PlayMode mode);
    /// Confirm saving changes for built-in Play, or launch immediately from the saved World.
    void playOpenWorldFromSpawn(PlayMode mode, const QString& spawn, bool shouldWaitForViewport);
    /// Start the built-in player for the open saved World from the given spawn.
    /// @param shouldWaitForViewport True when Play just opened the World: a game in the viewport starts once the
    /// viewport runs. Otherwise a viewport that is not running refuses at once with its separate-window offer.
    void launchBuiltInWorld(PlayMode mode, const QString& spawn, bool shouldWaitForViewport);
    /// Play the starting World in its own window with a standalone capture request into `directory`.
    void captureStandalone(const QString& directory);
    /// End a pending standalone capture launch with `refusal`, or as finished when it is empty.
    void endStandaloneCapture(const QString& refusal);
    /// Check off the GUI thread that the player can stand at the launch's spawn, then prepare Play when the spawn
    /// is clear, the check cannot run, or the browser build has no worker. A newer Play request, a World switch or
    /// an edit while the check runs drops its result.
    void checkSpawnThenPlay(PlayMode mode, const ToolLaunch& launch, foundation::uint64 generation);
    /// Prepare the World viewport or window for the launch and start the PlayWorld job.
    void prepareBuiltInPlay(PlayMode mode, ToolLaunch launch);
    /// Explain a spawn the player cannot stand at in the Play surface and offer Move Spawn, Make Solid or Show in
    /// World. A repair is one undoable World edit and never saves.
    /// @return True when Play may continue: the footing has no problem.
    [[nodiscard]] bool confirmPlaySpawnFooting(const QString& spawn, const SpawnFooting& footing);
    /// Save the open World and start the built-in player from spawn once the save has written it. An imported World
    /// can be busy re-checking its scene after an edit and defers its save until asset validation finishes; both are
    /// waited for. A newer Play request, a World or project switch, or a refused save stops the wait.
    /// @param shouldWaitForViewport As for launchBuiltInWorld: true when Play just opened the World.
    void playAfterSave(PlayMode mode, const QString& spawn, bool shouldWaitForViewport);
    /// Show stage on the Play notice for the World and spawn names of the Play being started, and update Stop.
    void showPlayStage(PlayProgressStage stage);
    /// Follow the PlayWorld job and the game's first frame on the Play notice once the job is requested: preparing,
    /// starting, waiting for the first frame, then the controls. Hides the notice when the job ends.
    void renderPlayProgress();
    /// Show the World document and open the project-relative World in it, asking about unsaved changes first.
    [[nodiscard]] bool openProjectWorld(const QString& relativeWorld);
    void BuildUi();
    void BuildMenus();
    void InitializeWorkspace();
    void ResetWorkspaceLayout();
    void arrangeDefaultDocks();
    /// Open the World lists tool window and bring its tabs forward.
    void showWorldLists();
    /// Apply the active keymap profile's resolved shortcuts to every shell and
    /// code-editor action (CE07/CE17). Called after BuildUi creates the actions
    /// and whenever the profile or an override changes.
    void applyKeymap();
    /// Give each tool window tab its dock's icon. Qt names the tabs but does not set their icons.
    void syncDockTabIcons();
    /// Size the default arrangement for this window: the Properties width and the bottom resources group (collapsed
    /// on short windows); the diagnostics stay closed until they have something to show.
    void applyDefaultDockSizes();
    /// Default height of the bottom tool-window group for the current window height.
    [[nodiscard]] foundation::int32 getDefaultBottomDockHeight() const;
    /// Default height of the bottom group when it opens with the project resources rather than diagnostics.
    [[nodiscard]] foundation::int32 getDefaultResourcesDockHeight() const;
    /// Every tool window, in the default arrangement's order.
    [[nodiscard]] QList<QDockWidget*> getToolWindows() const;
    /// The tool windows the default arrangement tabs together under the documents, resources first.
    [[nodiscard]] QList<QDockWidget*> getBottomToolWindows() const;
    /// True while any docked (not floating) tool window in the bottom dock area is open.
    [[nodiscard]] bool isBottomPanelVisible() const;
    /// View > Bottom Panel: hide every open bottom tool window, or bring back the ones it hid (the project resources
    /// when it hid none). Floating and side tool windows are left alone.
    void setBottomPanelVisible(bool isVisible);
    /// Check View > Bottom Panel while the bottom dock area shows a tool window.
    void syncBottomPanelAction();
    /// Focus Viewport: hide tool windows, toolbars and World chrome, or restore the exact
    /// arrangement captured on entry (dock state and the previously active document).
    void setViewportFocused(bool isFocused);
    /// Arrange the existing Source and World documents together; never creates a viewport/device.
    void showCodeAndViewport();
    /// View > Rendering Workspace: apply this project's remembered rendering layout, or the one suggested for what
    /// the user is doing on first entry. Does nothing but focus when that layout is already shown.
    void showRenderingWorkspace();
    [[nodiscard]] bool isRenderingWorkspaceVisible() const;
    // Rendering layouts (main_window_rendering_layouts.cpp).
    /// One arrangement to return to: documents, tool windows (in-session dock state), choice and focus.
    struct RenderingSnapshot final
    {
        QJsonObject Documents;
        QByteArray Tools;
        QString Choice;
        QPointer<QWidget> FocusOrNull;
    };
    void buildRenderingLayoutMenu(QMenu* viewMenu);
    void renderRenderingLayoutMenu();
    /// Apply choice (a preset or saved layout), with the arrangement it had when last left unless shouldUseOriginal.
    /// Waits while text composition is in progress. Saves nothing and starts no build.
    /// @return False when the choice could not be shown; the previous arrangement and focus are kept then.
    bool applyRenderingChoice(const QString& choice, bool shouldUseOriginal, bool isSuggested);
    [[nodiscard]] bool resolveRenderingChoice(const QString& choice,
                                              bool shouldUseOriginal,
                                              RenderingLayout& outLayout,
                                              RenderingLayout& outFallback,
                                              QStringList& outNotes) const;
    [[nodiscard]] bool prepareRenderingViews(const RenderingLayout& layout, QString& outProblem);
    void applyRenderingTools(const RenderingLayout& layout);
    void focusRenderingLayout(RenderingPreset preset);
    [[nodiscard]] RenderingSnapshot captureRenderingSnapshot() const;
    bool restoreRenderingSnapshot(const RenderingSnapshot& snapshot);
    void showPreviousRenderingLayout();
    void restoreRenderingPreset();
    void saveRenderingLayoutAs();
    void deleteSavedRenderingLayout(const QString& name);
    /// The current arrangement under name, with its docked managed tool windows.
    [[nodiscard]] RenderingLayout captureRenderingLayout(const QString& name, RenderingPreset preset) const;
    /// The session with the shown layout's arrangement recorded for its choice.
    [[nodiscard]] RenderingLayoutSession getRenderingSessionToSave() const;
    /// True when the views choice keeps visible are current in the well.
    [[nodiscard]] bool isRenderingChoiceShown(const QString& choice) const;
    [[nodiscard]] RenderingLayoutViews getRenderingViews() const;
    [[nodiscard]] RenderingLayoutCapabilities getRenderingCapabilities() const;
    [[nodiscard]] RenderingEntry getRenderingEntry() const;
    [[nodiscard]] QString getRenderingLayoutsFile() const;
    void loadSavedRenderingLayouts();
    /// After a display disconnects, move floating documents, tool windows and the editor back onto a screen.
    void recoverOffscreenWindows();
    void syncRenderingWindowActions();
    [[nodiscard]] bool isEditablePackageCodeActive() const;
    /// The arrangement to persist: the one Focus Viewport returns to while it is active.
    [[nodiscard]] QByteArray getPersistentLayoutState() const;
    /// Show and raise dock without focusing it; a reopened bottom tool window gets the default height.
    void openToolWindow(QDockWidget* dock);
    /// openToolWindow, then focus the tool window's content.
    void showToolWindow(QDockWidget* dock);
    void buildWindowMenu(QMenu* menu);
    void renderWindowDocuments(QMenu* menu);
    void openProjectItem(ProjectItemKind kind, const QString& path);
    /// Open an ordinary project text file as a code tab in the code editor area
    /// (CE01). A single click (isPreview) opens a preview tab; a load failure is
    /// reported in the status bar, where Open Externally stays available on
    /// native hosts. Files owned by a render-graph package route to its Source
    /// pane instead, in openProjectItem, before this is reached.
    void openCodeFile(const QString& path, bool isPreview, foundation::int32 line = 0, foundation::int32 column = 0);
    void changeProjectItem(ProjectItemAction action, ProjectItemKind kind, const QString& path);
    void removeProjectItems(ProjectItemKind kind, const QStringList& paths, bool shouldRemoveFolder);
    /// Explain why removing these project paths would leave ludus.rendering.json naming a missing World, scene or
    /// graph root, with the repair; empty when nothing binds them.
    [[nodiscard]] QString getGraphBindingRemovalBlock(const QStringList& paths) const;
    /// Show Project Settings' Render graph bindings with scope selected and the choices focused.
    void showGraphBindings(const GraphBindingScope& scope);
    /// Create the World Data declarations, and let them follow the World.
    void setupWorldData();
    void addWorldDataMenu(QMenu& inoutToolsMenu);
    /// Save edited declarations. False after telling the author why the file was not written.
    [[nodiscard]] bool saveWorldData();
    /// The World route: show the open World's graph choices, give it its own, or return it to the shared ones.
    void editWorldGraphBindings(WorldGraphBindingCommand command);
    /// The canvas route: bind a project root (project-relative main.lurender.json) to Worlds and scenes.
    void bindRenderGraph(const QString& rootPath, const QString& configuration);
    void activateErrorEntry(const ErrorListEntry& entry);
    /// Offer the preview warning's luminaire repair in a confirmation box (Cancel is the default) and apply it to the
    /// World on acceptance. Returns false when the warning offers no repair.
    bool offerLuminaireRepair();
    /// Offer the preview warning's sun in a confirmation box (Cancel is the default) when the World renders almost
    /// black, and add it to the World on acceptance. Returns false when the warning offers no sun.
    bool offerSunRepair();
    /// Offer to add the per-draw values World objects lack (RendererWorkspace::MakeUniformRepair) in a confirmation
    /// box (Cancel is the default) naming the objects and fields, apply it to the World on acceptance and stage a
    /// failed replacement graph again. Returns false when no repair is available.
    bool offerUniformRepair();
    void renderActiveDocument();
    /// The Project Explorer and Properties states for no project and for nothing selected.
    void renderEmptyStates();
    /// Keep pinned, visible graph and pending build controls available outside Focus Viewport.
    void updateContextStrip();
    /// Refresh the status bar's activity chip and problem counts from the current work.
    void renderActivity();
    void renderDocumentTitles();
    void renderGraphCommands();
    void showOptions();
    /// Open Tools > Wildlife Habitat over the terrains of the open World. Native builds only.
    void openWildlifeHabitat();
    void renderGraphErrors();
    void collapseResolvedGraphErrors();
    /// Show and raise the Error List for newly reported errors or warnings, without taking
    /// focus. Under Focus Viewport only the status bar announces them.
    void revealErrorList();
    void setupProfiling();
    /// Native GPU preview only: the Ray Paths panel of the renderer's ray path inspection.
    void setupRayPaths();
    /// Close the Ray Paths tool window when no capture is under way. A saved layout can bring it back
    /// open; it belongs on screen only while a capture is picked, built or inspected.
    void hideIdleRayPaths();
    void renderBuildErrors();
#if !defined(Q_OS_WASM)
    /// The Logic tool window: project C++ render callbacks.
    void setupRenderCallbacks();
    /// Save open code, then build the callbacks of target.
    void buildRenderCallbacks(const RenderCallbackTarget& target);
    /// Hand the current project and job state to the Logic window.
    void renderRenderCallbacks();
    /// Open the Logic window beside Properties, wide enough for its values.
    void showRenderCallbacks();
#endif
    void SaveWorkspaceLayout() const;
    [[nodiscard]] bool ConfirmProjectChange(const QString& action);
    void OpenProjectPath(const QString& path);
    [[nodiscard]] ProjectDescriptor DraftFromFields() const;
    void RenderFields();
    void RenderCapabilities();
    void RenderDocumentActions();
    /// Active document of the well, or null when no document is open.
    [[nodiscard]] QWidget* getActiveWorkspaceOrNull() const;
    /// Which history Undo and Redo act on now, following focus the way RenderDocumentActions does.
    enum class HistoryTarget : foundation::uint8
    {
        None,
        TextField,
        CodeEditor,
        Script,
        World,
        Renderer,
        Project,
        GraphBindings,
    };
    [[nodiscard]] HistoryTarget getHistoryTarget() const;
    /// Command name Undo (or Redo, with isRedo) would act on in target; empty when target has none.
    [[nodiscard]] QString getHistoryCommandName(HistoryTarget target, bool isRedo) const;
    /// Revision of target's history, or 0 for histories without one (text fields and scripts).
    [[nodiscard]] foundation::uint64 getHistoryRevision(HistoryTarget target) const;
    /// What the History panel shows for target.
    [[nodiscard]] EditHistoryState getHistoryState(HistoryTarget target) const;
    /// Refresh the History panel when it is visible; no work while it is closed.
    void renderHistory();
    /// Jump the active document to history position cursor, chosen in the History panel.
    void onHistoryJumpRequested(foundation::int32 cursor);
    /// Show the brief Undo/Redo notice over the document area.
    void showUndoFeedback(const QString& text);
    void CommitProjectFields();
    [[nodiscard]] bool SaveProjectSettings();
    void reloadProject(bool hasConfirmedProjectDiscard);
#if defined(Q_OS_WASM)
    [[nodiscard]] bool downloadBrowserProject();
#endif
    void RenderStatus();
    /// The setup notice for the current stage: what is wrong, progress while repairing, then confirmation.
    void renderSetupNotice(bool hasSetupProblem);
    /// The status bar's project readiness item: whether the project can build and run, apart from what the Editor is
    /// doing. setupPhrase is the phrase for a setup state that is neither a problem nor a check result.
    void renderReadiness(bool hasSetupProblem, const QString& setupPhrase);
    /// Open the repair guidance from the readiness item: bring a dismissed setup notice back with its details open,
    /// or, when nothing is wrong, check the setup again.
    void showSetupGuidance();
    /// Explain a project that failed to open on the Start Page.
    void renderWelcomeProblem();
    void RenderProperties();
    void RenderRecentProjects();
    /// True when the recent list's current row is a project, not the missing group's row.
    [[nodiscard]] bool hasSelectedRecentProject() const;
    /// Open or close the missing group: its projects are listed only while it is open.
    void setMissingRecentProjectsOpen(bool isOpen);

    WorldWorkspace* World_ = nullptr;
    ScriptWorkspace* Scripts_ = nullptr;
    // Created with the other work tabs in the constructor; never null afterwards.
    RendererWorkspace* Renderer_;
    ConfigurationWorkspace* Configuration_ = nullptr;
    ProjectRenderingSettings* mRenderingSettingsOrNull = nullptr;
    /// The project's World and scene graph bindings draft, shared by Project Settings, the World and the canvas.
    GraphBindingsDocument* mGraphBindingsOrNull = nullptr;
    GraphBindingsSettings* mGraphBindingsSettingsOrNull = nullptr;
    /// The project's World Data declarations, shared by the graph canvas and the World Data window.
    WorldDataDocument* mWorldDataOrNull = nullptr;
    /// The World document as those declarations read it.
    foundation::UniquePtr<WorldDocumentData> mWorldDocumentData;
    /// Reads mWorldDocumentData. The renderer's World Data host borrows its provider.
    foundation::UniquePtr<WorldDocumentScreens> mWorldScreens;
    QString mWorldDataPath;
    QWidget* ProjectSettings_ = nullptr;
    AudioWorkspace* Audio_ = nullptr;
    ContentWorkspace* Content_ = nullptr;
    bool AudioClosing_ = false;
    bool AudioLaunchPending_ = false;
    EditorController* Controller_ = nullptr;
    bool Rendering_ = false;
    bool CloseConfirmed_ = false;
    bool mShouldRestart = false;
    QObject* LastEditedField_ = nullptr;
    QMetaObject::Connection FocusUndoConnection_;
    QMetaObject::Connection FocusRedoConnection_;
    uint64 RenderedProjectEpoch_ = ~uint64{0};
    QStringList RenderedTargets_;

    // Local presentation preferences; never part of project/controller state.
    QString WorkspaceSettingsFile_;
    QString ProjectLayoutRoot_;
    uint64 ProjectLayoutEpoch_ = ~uint64{0};
    uint64 ResumeViewportEpoch_ = 0;
    bool ResumeViewport_ = false;
    /// A Build and Run launched into the World viewport is active (Play in the viewport).
    bool mIsPlayRunInViewport = false;
    /// A launch is running a game in its own window; the World viewport is labelled meanwhile.
    bool mIsRunElsewhere = false;
    /// A play session was running at the last state change; the next one is a start.
    bool mWasPlaySessionActive = false;
    /// Timing has been opened by a play session since the editor started or the layout was reset.
    bool mHasTimingOpenedForPlay = false;
    void SetProjectWorkspace(const QString& root, bool restore);
    void SaveProjectWorkspace() const;
    QByteArray DefaultLayout_;
    QDockWidget* InspectorDock_ = nullptr;
    QDockWidget* OutputDock_ = nullptr;
    // Constructed in the MainWindow member-initializer list, so none is ever
    // null (no nullable OrNull state); BuildUi only configures and places them.
    QDockWidget* TimingDock_;
    TimingPanel* Timing_;
    DocumentWell* mDocuments;
    // Central per-file code-tab area; constructed in BuildUi, never null after.
    CodeEditorArea* mCodeArea;
    /// Serves World JSON references to code tabs of `.world.json` files.
    WorldReferenceService* mWorldReferences;
    /// Formatting of the shader files that open from the Project Explorer.
    ShaderFileFormatting* mShaderFormatting;
    QScrollArea* mAudioDocument;
    QDockWidget* mProjectExplorerDock;
    ProjectExplorer* mProjectExplorer;
    /// The explorer, or in its place with no project open, a state that offers to open one.
    QStackedWidget* mProjectExplorerPagesOrNull = nullptr;
    StateView* mNoProjectExplorerOrNull = nullptr;
    QDockWidget* mPropertiesDock;
    /// The World's Lights / Materials / Environment tabs, under Properties on the right.
    QDockWidget* mWorldListsDock;
    QStackedWidget* mProperties;
    /// Properties with nothing to edit: says why, for the Start page and for a document without a selection.
    StateView* mNoProperties;
    QDockWidget* mErrorListDock;
    ErrorList* mErrorList;
    // The Search tool window and its scope provider (CE07); created in BuildUi
    // after the code area, so they are pointers rather than initializer-list
    // members, and are owned by their dock / this window.
    QDockWidget* mSearchDockOrNull = nullptr;
    SearchToolWindow* mSearchOrNull = nullptr;
    /// The References tool window (code editor M4): Find References results from package shaders.
    QDockWidget* mReferencesDockOrNull = nullptr;
    CodeReferencesWindow* mReferencesOrNull = nullptr;
    /// The Used By tool window (code editor M7): the graphs and programs that compile a package shader,
    /// or the Worlds that use a catalog asset, whichever was asked last.
    QDockWidget* mShaderUsagesDockOrNull = nullptr;
    RenderGraphShaderUsagesWindow* mShaderUsagesOrNull = nullptr;
    ContentWorldUsagesWindow* mContentUsagesOrNull = nullptr;
    /// The Shader Explorer tool window (rendering workspace RW2): the open render graph's passes, stages,
    /// entries and includes.
    QDockWidget* mShaderExplorerDockOrNull = nullptr;
    RenderGraphShaderExplorerWindow* mShaderExplorerOrNull = nullptr;
    /// The Algorithm Library tool window (#3695): the open render graph's compatible and rejected query providers.
    QDockWidget* mProviderLibraryDockOrNull = nullptr;
    RenderGraphProviderLibraryWindow* mProviderLibraryOrNull = nullptr;
    QDockWidget* mShaderTargetDockOrNull = nullptr;
    RenderGraphShaderTargetWindow* mShaderTargetOrNull = nullptr;
    CodeAreaSearchScope* mSearchScopeOrNull = nullptr;
    // The editor keymap (CE07/CE17 shortcut resolution): the active profile, the
    // user overrides and the resolved bindings applied to the shell's actions.
    CodeKeymap mKeymap;
    QDockWidget* mContentDock;
    QDockWidget* mRenderPreviewDock;
    QDockWidget* mProfilingDock;
    /// Ray Paths panel; null in builds without the native GPU preview.
    QDockWidget* mRayPathsDockOrNull = nullptr;
    QDockWidget* mRenderCallbacksDockOrNull = nullptr;
    RenderCallbackPanel* mRenderCallbacksOrNull = nullptr;
    /// Whether the panel was last shown for an active or unavailable capture, so it opens once per request.
    bool mHasShownRayPaths = false;
    ProfilingPanel* mProfilingPanel;
    QAction* mRecordProfileAction;
    QAction* mCaptureFrameAction;
    QToolBar* mStandardToolbar;
    QToolBar* mRenderGraphToolbar;
    QAction* mPinGraphToolbarAction;
    /// The Live Play session's Pause, Step, Resume, Fast-forward and Reload Code; shown only while a session runs.
    QToolBar* mSessionToolbar;
    QAction* mNewGraphAction;
    QAction* mOpenGraphAction;
    QAction* mRemoveUnusedShadersAction;
    QAction* mValidateGraphAction;
    QAction* mBuildGraphAction;
    QAction* mBuildPreviewGraphAction;
    QAction* mLivePreviewGraphAction;
    QAction* mCookGraphAction;
    QAction* mCancelGraphAction;
    QAction* mOptionsAction;
    QAction* mCommandPaletteAction;
    QAction* mRunInContextAction;
    QAction* mTabMovesFocusAction;
    QAction* mProjectSettingsAction;
    QAction* mResetLayoutAction;
    QAction* mFocusViewportAction;
    QAction* mBottomPanelAction;
    /// Bottom tool windows View > Bottom Panel hid, the one that was in front last; empty when it hid none.
    QList<QDockWidget*> mHiddenBottomToolWindows;
    QAction* mCodeViewportAction;
    QAction* mRenderingWorkspaceAction;
    QMenu* mRenderingLayoutMenuOrNull = nullptr;
    QAction* mSaveRenderingLayoutAction;
    QAction* mRestoreRenderingPresetAction;
    QAction* mPreviousRenderingLayoutAction;
    QAction* mFocusPaneAction;
    QAction* mFloatDocumentAction;
    QAction* mDockDocumentAction;
    RenderingLayoutLibrary mRenderingLibrary;
    RenderingLayoutSession mRenderingSession;
    RenderingSnapshot mPreviousRendering;
    bool mHasPreviousRendering = false;
    /// A layout request waiting for text composition to finish; empty when none.
    QString mPendingRenderingChoice;
    bool mIsPendingRenderingOriginal = false;
    TextCompositionWatch* mTextComposition;
    /// Main-window state captured when Focus Viewport started; empty otherwise.
    QByteArray mFocusRestoreState;
    /// Document that was active when Focus Viewport started; reactivated on exit.
    QWidget* mFocusRestoreDocumentOrNull = nullptr;
    bool mIsViewportFocused = false;
    QToolBar* GameToolbar_ = nullptr;
    StatusActivityBar* mActivityBarOrNull = nullptr;
    CodeStatusBar* mCodeStatusBarOrNull = nullptr;
    // Build output is parsed for the Error List after it stops changing briefly.
    QTimer mBuildErrorsTimer;
    QString mParsedBuildOutput;
    // Set when no saved layout was restored, so the first show sizes the default docks.
    bool mShouldSizeDefaultDocks = true;
    // Distinguish a temporarily hidden panel on the Start Page from one the author closed.
    bool mShouldRestoreWorldLists = false;

    /// What the setup notice is showing. It walks Needs repair, Working, Ready as a repair runs and succeeds.
    enum class SetupNoticeStage : foundation::uint8
    {
        Hidden,
        NeedsRepair,
        Working,
        Ready,
    };
    NoticeBanner* mSetupNoticeOrNull = nullptr;
    QPushButton* mSetupNoticeRepairOrNull = nullptr;
    QPushButton* mSetupNoticeCheckOrNull = nullptr;
    /// Whether the project can build and run, in the status bar beside the Editor's activity.
    StatusReadinessIndicator* mReadinessOrNull = nullptr;
    SetupNoticeStage mSetupNoticeStage = SetupNoticeStage::Hidden;
    /// Hides the "ready" confirmation a few seconds after a repair succeeds.
    QTimer* mSetupReadyTimerOrNull = nullptr;
    /// The Start Page's explanation of a project that could not be opened.
    StateView* mWelcomeProblemOrNull = nullptr;
    /// Setup problem whose notice the user dismissed; a different problem shows it again.
    QString mDismissedSetupProblem;

    // Project lifecycle presentation; controller actions own all operations.
    /// The page column whose sections share one label column.
    SettingsColumn* mProjectColumnOrNull = nullptr;
    QLabel* mProjectFolderOrNull = nullptr;
    QLabel* mProjectEngineOrNull = nullptr;
    QLabel* mProjectComponentsOrNull = nullptr;
    /// The saved descriptor's preset identity, beside the profile being edited.
    QLabel* mSavedProfileOrNull = nullptr;
    QLabel* mTargetPlatformsOrNull = nullptr;
    QPushButton* mChangePlatformsButtonOrNull = nullptr;
    /// The open project's ludus.platforms.json, read once per project epoch and again after a platforms change
    /// rather than on every state change.
    TargetPlatformsRecord mTargetPlatformsRecord;
    QString mTargetPlatformsRecordPath;
    foundation::uint64 mTargetPlatformsRecordEpoch = 0;
    /// Setup check state as a chip, its summary sentence, and the check's detail rows.
    StatusChip* mSetupChipOrNull = nullptr;
    QLabel* ProjectSetupStatus_ = nullptr;
    QWidget* mSetupDetailsOrNull = nullptr;
    QLabel* ProjectNextStep_ = nullptr;
    QPushButton* ProjectCheckButton_ = nullptr;
    QPushButton* ProjectRepairButton_ = nullptr;
    QPushButton* ProjectRunButton_ = nullptr;
    QPushButton* ProjectSaveButton_ = nullptr;
    QPushButton* ProjectStopButton_ = nullptr;
    QPushButton* mUseEditorEngineButtonOrNull = nullptr; // shown when the pinned engine is stale or unusable

    // Settings form controls.
    QLineEdit* NameEdit_ = nullptr;
    QComboBox* ProviderBox_ = nullptr;
    QLineEdit* SourceDirEdit_ = nullptr;
    QComboBox* PresetBox_ = nullptr;
    QComboBox* TargetBox_ = nullptr; // editable; executable dropdown after Configure
    QLineEdit* CwdEdit_ = nullptr;
    QListWidget* ArgsList_ = nullptr;

    // Actions / status.
    QWidget* Welcome_ = nullptr;
    QPushButton* WelcomeNewButton_ = nullptr;
    /// Says why New Project is unavailable; hidden while it is available.
    QLabel* mWelcomeNewReasonOrNull = nullptr;
    QAction* CloseProjectAction_ = nullptr;
    QListWidget* RecentList_ = nullptr;
    StateView* mRecentEmptyStateOrNull = nullptr;
    QPushButton* RecentOpenButton_ = nullptr;
    QPushButton* mRecentRemoveButtonOrNull = nullptr;
    /// Forgets every recent project whose file is missing; hidden when none is.
    QPushButton* mRecentRemoveMissingButtonOrNull = nullptr;
    /// Whether the Start Page lists the missing recent projects; closed until the person opens the group.
    bool mIsMissingRecentProjectsOpen = false;
    QPushButton* mSampleButtonOrNull = nullptr;
    QPushButton* BrowseProjectButton_ = nullptr;
    QMenu* RecentMenu_ = nullptr;
    QAction* ClearRecentAction_ = nullptr;
    QStringList RecentProjectsStamp_;
    QAction* NewProjectAction_ = nullptr;
    QAction* CheckSetupAction_ = nullptr;
    QAction* SetupProjectAction_ = nullptr;
    QAction* OpenAction_ = nullptr;
    QAction* SaveAction_ = nullptr;
    QAction* UndoAction_ = nullptr;
    QAction* RedoAction_ = nullptr;
    /// Edit/View › History: shows the History tool window.
    QAction* mHistoryActionOrNull = nullptr;
    /// History tool window and its panel; created in BuildUi.
    QDockWidget* mHistoryDockOrNull = nullptr;
    EditHistoryPanel* mHistoryPanelOrNull = nullptr;
    /// Brief "Undid: ..." notice; created on first use.
    UndoFeedbackToast* mUndoToastOrNull = nullptr;
#if defined(Q_OS_WASM)
    QAction* ExportProjectAction_ = nullptr;
#endif
    QAction* ReloadAction_ = nullptr;
    QAction* ConfigureAction_ = nullptr;
    QAction* BuildAction_ = nullptr;
    QAction* BuildRunAction_ = nullptr;
#if defined(Q_OS_MACOS)
    QAction* mBuildRunWithoutWindowActionOrNull = nullptr;
#endif
    QAction* BuildDebugAction_ = nullptr;
    QAction* SetupReleaseAction_ = nullptr;
    QAction* PackageReleaseAction_ = nullptr;
    QAction* StopAction_ = nullptr;
    QAction* ClearAction_ = nullptr;
    QAction* CopyAction_ = nullptr;
    QAction* PlayAction_ = nullptr;
    QAction* BuildReloadAction_ = nullptr;
    QAction* AutoReloadAction_ = nullptr;
    QAction* ReloadAssetAction_ = nullptr;
    QAction* PauseAction_ = nullptr;
    QAction* StepAction_ = nullptr;
    QAction* ResumeAction_ = nullptr;
    QAction* const mFastForwardAction;
    /// Play > Play Settings...: Set Up Play without starting the game.
    QAction* const mPlaySettingsAction;
    /// Play > Play From Selected Spawn: play the open World from its selected spawn once, leaving the saved start.
    QAction* const mPlaySelectedSpawnAction;
    /// Play > Play on Device...: open Play on Device to deploy the current viewport view to a paired physical iPad.
    QAction* const mPlayOnDeviceAction;
    /// Play > Deploy to Device: one-action repeat using the saved local device and development signing profile.
    QAction* const mPlayOnDeviceRepeatAction;
    /// Non-modal Play on Device window; null until first opened.
    QPointer<PlayOnDeviceDialog> mPlayOnDeviceDialogOrNull;
    [[nodiscard]] PlayOnDeviceSnapshot capturePlayOnDeviceSnapshot() const;
    void openPlayOnDevice(bool shouldStartImmediately);
    /// A prepared built-in Play snapshot retained so Restart replays the accepted state unchanged.
    struct AcceptedPlaySnapshot final
    {
        foundation::UniquePtr<QTemporaryDir> Directory;
        QString SnapshotPath;
        QString WorldPath;
        QString SpawnEntity;
        PlayMode Mode{};
        QString WorldName;
        QString SpawnName;
        QString RasterNote;
        QString WorldGraph;
        bool IsUnsaved = false;
        bool HasSkyControls = false;
        bool HasClimateControls = false;
        bool HasHostedAmbienceControls = false;
    };
    /// Identifies the newest project Play waiting before its job starts (World save, World viewport, spawn check,
    /// audio shutdown); a newer request, Stop or Cancel retires older ones.
    uint64 mPlayWaitGeneration = 0;
    /// Snapshot accepted by the current (or starting) built-in Play session.
    AcceptedPlaySnapshot mAcceptedPlay;
    /// Candidate replacement snapshot being prepared by Play With Latest Edits.
    AcceptedPlaySnapshot mCandidatePlay;
    /// Prepared replacement promoted once the previous session reaches Idle.
    AcceptedPlaySnapshot mPromotedPlay;
    /// Separate tool process preparing a replacement snapshot while the accepted Play session stays live.
    ToolProcess* mCandidatePlayToolOrNull = nullptr;
    uint64 mCandidatePlayGeneration = 0;
    bool mHasCandidatePlayResult = false;
    bool mIsCandidatePlaySucceeded = false;
    QString mCandidatePlayMessage;
    /// Whether the active built-in Play session started from applied unsaved edits.
    bool mIsPlayUnsaved = false;
    /// True while Restart or Play With Latest Edits waits for the old session to stop before relaunching.
    bool mIsPlayTransitioning = false;
    /// Failure or guidance from the latest Play With Latest Edits attempt, shown until cleared or Stop.
    QString mPlayReplacementNote;
    /// A standalone capture's request directory, carried by the next built-in Play launch.
    QString mStandaloneCaptureDirectory;
    /// The PlayWorld job that carries a standalone capture; zero without one.
    uint64 mStandaloneCaptureJob = 0;
    /// The Play notice: the stage built-in World Play has reached, Cancel, then the game's controls.
    PlayProgressNotice* mPlayProgressOrNull = nullptr;
    /// The World and spawn display names, and where the game plays, of the Play the notice follows.
    QString mPlayWorldName;
    QString mPlaySpawnName;
    /// What Engine Raster leaves out of the Starting World, for the Play notice; empty when nothing.
    QString mPlayRasterNote;
    /// The explicit graph the next launchBuiltInWorld requests once, such as engine:raster after a refusal.
    QString mNextPlayGraph;
    /// The last built-in Play's mode and spawn, so a one-run Engine Raster Play repeats it.
    PlayMode mLastPlayMode{}; // InViewport; the enum is only declared here.
    QString mLastPlaySpawn;
    bool mIsPlayProgressInViewport = false;
    /// The Live Play tooltip, restored when a project with a custom game opens after a built-in one.
    QString mLivePlayToolTip;
    QAction* RefreshPropertiesAction_ = nullptr;
    QAction* UndoSessionAction_ = nullptr;
    QAction* RedoSessionAction_ = nullptr;
    QAction* UndoTuningAction_ = nullptr;
    QAction* RedoTuningAction_ = nullptr;
    QAction* SaveTuningAction_ = nullptr;
    QAction* DiscardTuningAction_ = nullptr;
    QTableWidget* Properties_ = nullptr;
    QPushButton* ApplySessionButton_ = nullptr;
    QPushButton* ApplyDocumentButton_ = nullptr;
    QString PropertiesStamp_;
    QPushButton* AddArgButton_ = nullptr;
    QPushButton* RemoveArgButton_ = nullptr;
    QLabel* StatusLabel_ = nullptr;
    QLabel* RuntimeLabel_ = nullptr;
    QPlainTextEdit* Output_ = nullptr;
};

} // namespace ludus::editor
