#pragma once

// EditorController: validates actions, advances WorkspaceState, executes effects
// (project load/save, tool start/cancel) and publishes exactly one state-change
// notification per step (design.md sections 3, 5, 6, 9).
//
// Private editor header (not installed). The controller is the only owner of
// WorkspaceState, project/history stores, ToolProcess and LogBuffer; MainWindow
// renders controller state and emits actions. There is no global event bus or singleton.

#include "internal/document_history.h"
#include "internal/log_buffer.h"
#include "internal/play_process.h"
#include "internal/project_store.h"
#include "internal/recent_projects.h"
#include "internal/source_watch.h"
#include "internal/timing_view.h"
#include "internal/tool_process.h"
#include "internal/workspace.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace ludus::editor
{

// Where to find the trusted tooling adapter/interpreter (resolved by
// scripts/editor and passed to the application). The controller never imports a
// Python adapter named in the descriptor.
/// One finished callback build.
struct RenderCallbackBuildResult final
{
    bool IsSuccessful = false;
    bool IsCancelled = false;
    ResultCode Code = ResultCode::Ok;
    /// Failure text for display.
    QString Message;
    /// Bounded compiler and CMake output of this build.
    QString Output;
    /// Published generation of a successful build.
    RenderCallbackBuild Build;
};

struct ToolingPaths
{
    QString PythonPath;  // absolute managed interpreter
    QString AdapterPath; // absolute editor_tool.py
    QString ToolingRoot; // absolute tooling checkout
    /// Absolute path of the built-in first-person player that Play starts for a World. Empty selects the player
    /// installed beside the editor executable; tests name a player of their own. The default member initializer
    /// keeps the existing three-path initializers complete.
    QString BuiltInPlayerPath{};
    /// Absolute path of the editor executable whose `--prepare-world` writes the World snapshot Play starts.
    /// Empty selects this editor; a test that is not itself the editor names the editor it built.
    QString EditorExecutablePath{};
};

struct ProjectCreationOptions
{
    QString Destination;
    QString Name;
    QString Sdk;
    bool PrepareEngine = false;
    bool ShouldAddGitHubCi = false;
    /// Native target platforms to record, such as linux-x64; empty records the host platform.
    QStringList Platforms;
    /// Bundled project template (ludus_tools.templates). A browser session always creates the minimal project.
    QString Template = QStringLiteral("minimal");
};

// One recorded command invocation for Copy Job Details (bounded).
struct CommandRecord
{
    QString Stage;
    QStringList Argv;
    QString Cwd;
};

enum class PlayPhase : foundation::uint8
{
    Stopped,
    Starting,
    Running,
    Paused,
    Stopping,
    CleanupUnknown
};
struct PlaySnapshot
{
    PlayPhase Phase = PlayPhase::Stopped;
    uint64 Epoch = 0;
    QString Session;
    QString Generation;
    QString Message;
    QString StartupError;
    foundation::int64 HostPid = 0;
    QStringList HostArgv;
    QString HostCwd;
    QString SdkIdentity;
    bool DebuggerStopped = false;
    bool IsFastForwarding = false;
    uint64 FastForwardMultiplier = 0;
    uint64 SchemaEpoch = 0;
    uint64 SchemaVersion = 0;
    QJsonArray Properties;
    QJsonObject HostStatus;
    /// Runtime timing from the latest Status result; meaningful while HasTiming.
    TimingSnapshot Timing;
    /// Whether Timing holds a validated runtime report for this session.
    bool HasTiming = false;
    /// Why the latest timing record was rejected; empty when it was accepted.
    QString TimingMessage;
    QJsonObject ScriptStatus;
    /// Latest `trace` reply of the Script Debug channel (see play_capture.h); empty until one arrives.
    QJsonObject ScriptTrace;
    bool ScriptPaused = false;
    bool ScriptBusy = false;
    QString ScriptMessage;
    QString ScriptAction;
    bool TuningDocumentAvailable = false;
    bool TuningDocumentDirty = false;
    bool TuningCanUndo = false;
    bool TuningCanRedo = false;

    /// Whether Editor Pause holds a session whose script is suspended, for example by a breakpoint that a Step
    /// reached. GameHost then answers Step and Resume with Busy until the debugger resumes the script.
    [[nodiscard]] LUDUS_INLINE bool IsPausedInScript() const noexcept
    {
        return Phase == PlayPhase::Paused && ScriptPaused == true;
    }
    /// Whether GameHost accepts ScriptDebug commands: while Play runs, or under Editor Pause only for a suspended
    /// script. An outstanding request (ScriptBusy) is a separate condition.
    [[nodiscard]] LUDUS_INLINE bool CanDebugScripts() const noexcept
    {
        return DebuggerStopped == false && (Phase == PlayPhase::Running || IsPausedInScript() == true);
    }
};

/// Undo history name of a project-settings edit from before to after: the field that changed ("Rename Project",
/// "Change Build Preset", ...), or "Edit Project Settings" when several fields changed.
[[nodiscard]] const char* GetProjectEditName(const ProjectDescriptor& before, const ProjectDescriptor& after);

class EditorController : public QObject
{
    Q_OBJECT
public:
    explicit EditorController(ToolingPaths tooling, QObject* parent = nullptr, const QString& recentProjectsPath = {});

    LUDUS_INLINE void SetConfigurationValidator(const QString& path) noexcept
    {
        mConfigurationValidator = path;
    }
    [[nodiscard]] const ToolingPaths& Tooling() const noexcept
    {
        return Tooling_;
    }
    [[nodiscard]] const WorkspaceState& State() const noexcept
    {
        return State_;
    }
    [[nodiscard]] const LogBuffer& Log() const noexcept
    {
        return Log_;
    }
    [[nodiscard]] const QList<RecentProject>& RecentProjects() const noexcept
    {
        return RecentProjects_.Entries();
    }
    [[nodiscard]] Capabilities Caps() const;
    [[nodiscard]] const PlaySnapshot& PlayState() const noexcept
    {
        return PlayState_;
    }
    [[nodiscard]] bool CanPlay() const;
    [[nodiscard]] bool CanBuildReload() const;

    // Expose the store so tests can inject fault hooks.
    [[nodiscard]] ProjectStore& Store() noexcept
    {
        return Store_;
    }

    // Actions (validated centrally). Each applies at most one transition and
    // emits StateChanged exactly once when it changes state.
    [[nodiscard]] bool CloseProject();
    void OpenProject(const QString& descriptorPath);
    void ClearRecentProjects();
    /// Forget one recent project, for example one whose descriptor has gone missing.
    void RemoveRecentProject(const QString& descriptorPath);
    void EditDraft(const ProjectDescriptor& draft, bool shouldMerge = false);
    void UndoProjectEdit();
    void RedoProjectEdit();
    /// Undo or redo to project-settings history position `cursor` in one step; false leaves the draft as is.
    [[nodiscard]] bool JumpToProjectHistory(foundation::usize cursor);
    [[nodiscard]] bool CanUndoProject() const;
    [[nodiscard]] bool CanRedoProject() const;
    /// The project-settings undo history with its command names, for presentation.
    [[nodiscard]] const DocumentHistory<ProjectDescriptor>& GetProjectHistory() const noexcept
    {
        return ProjectHistory_;
    }
    [[nodiscard]] uint64 ProjectRevision() const noexcept
    {
        return ProjectHistory_.Revision();
    }
    ResultCode Save();
    bool Reload();
    void Configure();
    void Build();
    /// Build and run the configured target. hostedWindowAddress, when set, is the game's
    /// hosted-window channel: the game then opens in the editor's viewport (Play in the viewport).
    void BuildRun(const QString& hostedWindowAddress = {}, bool shouldWaitForGameWindow = false);
    /// @brief Start later games played in the viewport with Metal's capture layer.
    ///
    /// Applies to every launch with a hosted-window address; a running game keeps how it started.
    void SetHostedCaptureLayer(bool isEnabled) noexcept;
    [[nodiscard]] bool CanPlayWorld() const;
    void PlayWorld(const ToolLaunch& launch);
    /// Whether the active PlayWorld job's player reported its first presented frame, so the game takes input.
    /// False before that report, for every other job and once the job ends.
    [[nodiscard]] bool IsRuntimeReady() const noexcept;
    [[nodiscard]] bool IsGameWindowLaunch() const noexcept;
    void BuildDebug(const QString& debugger = {}, bool setup = false);
    /// Update the clean external project using the engine version the user confirmed.
    void MigrateProject(const QString& engineVersion);
    void CheckProjectSetup();
    /// Mark the current project's setup incomplete after a trusted rendering job detects missing tools.
    /// Owner-thread only; does not run tools, mutate project settings or clear an existing problem.
    /// Empty messages and closed projects are ignored. A fresh successful check or verified repair
    /// clears the notice; a read-only check already in flight cannot dismiss the newer problem.
    void ReportProjectSetupProblem(const QString& problem);
    void SetupProject(const QString& sdk, const QString& webSdk, bool prepareEngine, bool disableWeb = false);
    /// Rebuild and install this editor's engine, select it for the project and verify the
    /// project build. Offered when the last check reported a stale or unusable engine pin.
    /// When the project's CI still builds another revision, success emits CiPinOffered.
    void UseEditorEngine();
    /// Move the project's CI pin as `offer` describes, after the user confirmed it. Requires
    /// CanProjectSetup; the tooling refuses with Conflict when the project's CI files or this
    /// editor's checkout changed since the offer. CiPinFinished reports the outcome.
    void PinCi(const CiPinOffer& offer);
    void CreateProject(const ProjectCreationOptions& creation);
    void SetupRelease(const QString& platform, const QString& itchTarget);
    /// Record `platforms` as the saved project's targets and regenerate its CI workflow while it is still
    /// generated. Requires CanChangePlatforms; PlatformsChangeFinished reports the outcome.
    void ChangePlatforms(const QStringList& platforms);
    /// Package the saved project. Without `sdk`, the project's Release engine is used, or this editor's when it is
    /// already prepared. When neither exists, ReleaseEngineOffered follows and nothing has changed.
    /// @param shouldPrepareEngine Build this editor's Release engine first when the project has none.
    void PackageRelease(const QString& profile,
                        const QString& version,
                        const QString& sdk,
                        bool shouldPrepareEngine = false);
    void Play();
    void BuildReload();
    void ReloadClearConfiguration(const QString& source);
    void SetAutoReload(bool enabled);
    [[nodiscard]] bool AutoReloadEnabled() const noexcept
    {
        return Watch_.Active();
    }
    void PlayCommand(const QString& command);
    /// Whether Step and Resume can act: Play is paused and no suspended script holds its tick.
    [[nodiscard]] bool CanAdvancePausedPlay() const noexcept;
    [[nodiscard]] bool CanSetPlayFastForward() const;
    void TogglePlayFastForward();
    void CookScripts();
    /// Build & Apply for project C++ render callbacks (the Logic window). RenderCallbackBuildFinished always follows.
    void BuildRenderCallbacks(const RenderCallbackTarget& target);
    /// Whether BuildRenderCallbacks can start now.
    [[nodiscard]] bool CanBuildRenderCallbacks() const;
    void ScriptCommand(const QJsonObject& command);
    [[nodiscard]] QString AuthorizeNativeDebugger(qint64 pid);
    void RefreshProperties();
    void RefreshSessionDetails();
    /// Request runtime timing (a Status command) while a session runs. At most
    /// one timing request is outstanding; the Timing panel calls this on its own
    /// refresh timer only while it is visible.
    void RefreshTiming();
    [[nodiscard]] bool CanEditProperties() const;
    void EditProperty(int row, const QString& text);
    void UndoSessionEdit();
    void RedoSessionEdit();
    [[nodiscard]] bool CanUndoSession() const;
    [[nodiscard]] bool CanRedoSession() const;
    [[nodiscard]] bool CanApplyToTuningDocument(int row) const;
    [[nodiscard]] bool CanSaveTuningDocument() const noexcept;
    void ApplyLivePropertyToTuningDocument(int row);
    void SaveTuningDocument();
    void DiscardTuningDocumentDraft();
    void UndoTuningDocument();
    void RedoTuningDocument();
    void Stop();
    void ClearOutput();
    void AppendNativeDebuggerOutput(const QString& text, bool isError);

    // A bounded text record for Copy Job Details (design section 10).
    [[nodiscard]] QString JobDetails() const;

    // Request to close. Returns true if the application may close immediately;
    // false if a job is active (caller must offer Stop and Close).
    [[nodiscard]] bool RequestClose();

Q_SIGNALS:
    // Published after any state/log change. Rendering reads State()/Log(); it
    // must not trigger new edit actions (reentrancy is deferred by the window).
    void NativeDebuggerAuthorization(const QString& request, bool isAuthorized, const QString& message);
    void StateChanged();
    void StartupRecooked();
    void WorldPlayTraceStarted(const QString& world);
    void WorldPlayTraceOutput(const QString& chunk);
    void WorldPlayTraceEnded();
    void ScriptCookDiagnosticsReady(const QString& diagnostics, bool isSuccessful);
    /// A callback build ended, was cancelled or could not start.
    void RenderCallbackBuildFinished(const ludus::editor::RenderCallbackBuildResult& result);
    void DebuggerSetupRequested();
    /// Offer a one-time update after the read-only inspection on Open, even if that inspection failed.
    void ProjectUpdateOffered();
    void ProjectUpdateFailed(const QString& message);
    /// A PlayWorld job stopped before launch because the World cannot start with its bound render graph.
    /// @param world The project-relative World that Play prepared.
    /// @param graph The explicit graph the failed run requested; empty for the World's bound default.
    /// @param message The job's explanation, which names the missing support and the repair.
    void WorldGraphUnavailable(const QString& world, const QString& graph, const QString& message);
    /// A ChangePlatforms job finished. On success the project has been reloaded and `text` is the tooling
    /// summary, including any workflow edits to make by hand; on failure `text` is the reason.
    void PlatformsChangeFinished(bool isSuccessful, const QString& text);
    /// "Use this editor's engine" succeeded and the project's CI still builds another Ludus revision.
    /// The window asks the user before calling PinCi; nothing has changed yet.
    void CiPinOffered(const CiPinOffer& offer);
    /// A PinCi job finished. `text` is the tooling summary on success, including whether CI installs
    /// published SDKs or builds the SDK from source; on failure it is the reason.
    void CiPinFinished(bool isSuccessful, const QString& text);
    /// A Package job stopped because no Release engine is ready. The window asks the user, then packages
    /// `profile` and `version` again with shouldPrepareEngine.
    void ReleaseEngineOffered(const QString& profile, const QString& version);

private Q_SLOTS:
    void OnToolEvent(const ProtocolEvent& event);
    void OnPlayEvent(const QJsonObject& event);

private:
    void StartJob(ActionKind kind, ToolOperation operation, const ToolLaunch& options = {});
    /// Report the callback build that just ended with result.
    void finishRenderCallbackBuild(const LastResult& result);
    /// Append one whole line to the output log.
    void appendLogLine(const char* line);
    void scheduleSetupCheck(bool shouldOfferUpdate = false);
    void RememberProject();
    void Publish();
    void InvalidateDraftTargets();
    void RecordCommand(const QString& stage, const QStringList& argv, const QString& cwd);
    [[nodiscard]] QString ResolveDescriptorPath() const;
    void ActivateGeneration(const QString& path);
    [[nodiscard]] QString NextPlayRequest();
    void SubmitEdit(const QJsonObject& edit);
    void ReplaySessionEdit(bool undo);
    void SendTuningDocumentCommand(QJsonObject command, bool closeWhenClean = false);

    ToolingPaths Tooling_;
    QString mConfigurationValidator;
    WorkspaceState State_;
    DocumentHistory<ProjectDescriptor> ProjectHistory_;
    bool Saving_ = false;
    ProjectStore Store_;
    RecentProjectStore RecentProjects_;
    LogBuffer Log_;
    bool mIsHostedCaptureLayerEnabled = false;
    ToolProcess Tool_;
    PlayProcess Play_;
    SourceWatch Watch_;
    uint64 SetupCheckJob_ = 0;
    QString PendingSetupDetails_;
    foundation::uint64 mPlatformsJob = 0;
    QString mPendingPlatformDetails;
    std::optional<CiPinOffer> mPendingCiPinOffer;
    foundation::uint64 mCiPinJob = 0;
    // The confirmed move followed a repair that failed on the project's pin check: repair again after it.
    bool mShouldRepairAfterCiPin = false;
    // The running Package job's request, repeated when the user agrees to prepare its engine.
    foundation::uint64 mPackageJob = 0;
    QString mPackageProfile;
    QString mPackageVersion;
    QString mPendingCiPinDetails;
    bool SetupCheckPending_ = false;
    foundation::uint64 mProjectUpdateEpoch = 0;
    PlaySnapshot PlayState_;
    uint64 NextPlayRequest_ = 1;
    bool GenerationJob_ = false;
    QString PublishedGeneration_;
    QString mNativeDebuggerRequest;
    QString ScriptRequest_;
    QString PropertyRequest_;
    QString TimingRequest_;
    /// Latest Step request; its Busy reply asks for the Status that reports a suspended script.
    QString mStepRequest;
    QString mFastForwardRequest;
    QJsonArray PropertyChunks_;
    uint64 PropertyCount_ = 0;
    QString EditRequest_;
    struct SessionEdit
    {
        QJsonObject Before;
        QJsonObject After;
        QJsonObject Expected;
        QString Generation;
        uint64 SchemaEpoch = 0;
        uint64 SchemaVersion = 0;
    } PendingEdit_;
    QList<SessionEdit> SessionUndo_;
    QList<SessionEdit> SessionRedo_;
    QJsonObject EditReply_;
    enum class EditIntent : foundation::uint8
    {
        New,
        Undo,
        Redo
    };
    EditIntent EditIntent_ = EditIntent::New;
    QString TuningDocumentRequest_;
    QString TuningDocumentDigest_;
    bool TuningDocumentDirty_ = false;
    bool TuningDocumentAvailable_ = false;
    bool TuningCanUndo_ = false;
    bool TuningCanRedo_ = false;
    bool TuningDocumentCloseAfterRequest_ = false;

    // Bounded Copy Job Details storage for the current/last job.
    QList<CommandRecord> Commands_;
    QStringList Transitions_;
    qint64 LastPid_ = 0;
    /// The job whose player reported its first frame or opened a verified game window.
    uint64 mReadyRuntimeJob = 0;
    QString mWorldTracePath;
    bool mIsGameWindowLaunch = false;
    foundation::uint64 ScriptCookJob_ = 0;
    QString ScriptCookOutput_;
    foundation::uint64 mRenderCallbackJob = 0;
    RenderCallbackBuildResult mRenderCallbackBuild;
    QString PendingCreatedProject_;
    bool PendingDebuggerPrompt_ = false;
    bool mShouldPromptWorldGraph = false;
    QString mPlayWorldGraph;
};

} // namespace ludus::editor
