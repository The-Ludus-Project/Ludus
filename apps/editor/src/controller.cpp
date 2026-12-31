#include "internal/controller.h"

#include "internal/editor_files.h"
#include <QCoreApplication>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/log.hpp>

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTimer>

namespace ludus::editor
{
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_EDITOR_CTRL, "Editor");

Phase PhaseFromStage(const QString& stage)
{
    if (stage == QStringLiteral("configuring"))
    {
        return Phase::Configuring;
    }
    if (stage == QStringLiteral("building"))
    {
        return Phase::Building;
    }
    if (stage == QStringLiteral("publishing"))
    {
        return Phase::Publishing;
    }
    if (stage == QStringLiteral("launching"))
    {
        return Phase::Launching;
    }
    if (stage == QStringLiteral("running"))
    {
        return Phase::Running;
    }
    if (stage == QStringLiteral("stopping"))
    {
        return Phase::Stopping;
    }
    return Phase::Starting;
}

const char* PhaseName(Phase phase)
{
    switch (phase)
    {
        case Phase::Idle:
            return "Idle";
        case Phase::Starting:
            return "Starting";
        case Phase::Configuring:
            return "Configuring";
        case Phase::Building:
            return "Building";
        case Phase::Publishing:
            return "Publishing";
        case Phase::Launching:
            return "Launching";
        case Phase::Debugging:
            return "Debugging";
        case Phase::Running:
            return "Running";
        case Phase::Stopping:
            return "Stopping";
        case Phase::CleanupUnknown:
            return "CleanupUnknown";
    }
    return "Idle";
}
} // namespace

EditorController::EditorController(ToolingPaths tooling, QObject* parent, const QString& recentProjectsPath)
    : QObject(parent), Tooling_(std::move(tooling)), RecentProjects_(recentProjectsPath), Tool_(this), Play_(this)
{
    if (RecentProjects_.Load() == false)
    {
        LUDUS_LOG_TEXT(LOG_EDITOR_CTRL, Warning, "could not load recent projects; starting with an empty history");
    }
    // Bind tool events to this controller's lifetime; the queued connection
    // defers delivery to the next event-loop turn so a reentrant mutation from
    // inside a notification cannot corrupt state.
    connect(&Tool_, &ToolProcess::Event, this, &EditorController::OnToolEvent, Qt::QueuedConnection);
    connect(&Play_, &PlayProcess::Event, this, &EditorController::OnPlayEvent);
    connect(&Watch_, &SourceWatch::BuildRequested, this, &EditorController::BuildReload);
    connect(&Watch_, &SourceWatch::Failed, this, [this](const QString& message) {
        PlayState_.Message = message;
        Publish();
    });
    connect(&Play_, &PlayProcess::Finished, this, [this](bool confirmed) {
        PlayState_.Phase = confirmed ? PlayPhase::Stopped : PlayPhase::CleanupUnknown;
        PlayState_.Properties = {};
        PropertyRequest_.clear();
        if (confirmed && TuningDocumentDirty_ == false)
        {
            TuningDocumentAvailable_ = false;
            TuningDocumentDigest_.clear();
            TuningCanUndo_ = TuningCanRedo_ = false;
            PlayState_.TuningDocumentAvailable = false;
            PlayState_.TuningDocumentDirty = false;
            PlayState_.TuningCanUndo = PlayState_.TuningCanRedo = false;
        }
        else if (confirmed == false && TuningDocumentDirty_)
        {
            PlayState_.Message =
                QStringLiteral("Play supervisor exited with an unsaved tuning draft; recovery is unknown");
        }
        Publish();
    });
    connect(
        &Tool_,
        &ToolProcess::Finished,
        this,
        [this]() {
            if (mProjectUpdateEpoch != 0 && mProjectUpdateEpoch == State_.ProjectEpoch)
            {
                mProjectUpdateEpoch = 0;
                if (State_.ActiveAction == ActionKind::ProjectMigrate)
                {
                    if (State_.Result.Kind == Outcome::Success || State_.Result.Kind == Outcome::Cancelled)
                    {
                        // Cancellation can race the paired commit. Read back the actual descriptor in either case.
                        if (Reload() == true)
                        {
                            return;
                        }
                    }
                    Q_EMIT ProjectUpdateFailed(State_.Result.Message);
                }
                else if (Caps().CanOpen == true && CanStartJob(State_, ActionKind::ProjectMigrate) == true)
                {
                    Q_EMIT ProjectUpdateOffered();
                }
            }
            const QString created = PendingCreatedProject_;
            PendingCreatedProject_.clear();
            if (created.isEmpty() == false && State_.Result.Kind == Outcome::Success)
            {
                OpenProject(QDir(created).filePath(QStringLiteral("ludus.project.json")));
            }
            std::optional<CiPinOffer> ciPinOffer;
            ciPinOffer.swap(mPendingCiPinOffer);
            bool shouldRepairAgain = false;
            if (mCiPinJob != 0)
            {
                const bool isSuccessful = State_.Result.Kind == Outcome::Success;
                QString text = isSuccessful == true ? mPendingCiPinDetails : State_.Result.Message;
                text = text.isEmpty() == true ? State_.Result.Message : text;
                // The project checks its engine against the pin, so its failed repair can now succeed.
                shouldRepairAgain = isSuccessful == true && mShouldRepairAfterCiPin == true;
                if (shouldRepairAgain == true)
                {
                    text += QStringLiteral("\nRepairing the project again with this engine.");
                }
                mCiPinJob = 0;
                mShouldRepairAfterCiPin = false;
                mPendingCiPinDetails.clear();
                Q_EMIT CiPinFinished(isSuccessful, text);
            }
            if (mPlatformsJob != 0)
            {
                // The tooling wrote ludus.platforms.json (and perhaps the workflow); the descriptor is unchanged.
                const bool isSuccessful = State_.Result.Kind == Outcome::Success;
                const QString text = isSuccessful == true ? mPendingPlatformDetails : State_.Result.Message;
                mPlatformsJob = 0;
                mPendingPlatformDetails.clear();
                Q_EMIT PlatformsChangeFinished(isSuccessful, text.isEmpty() == true ? State_.Result.Message : text);
            }
            const bool shouldOfferReleaseEngine = mPackageJob != 0 && State_.Result.Kind == Outcome::Failed &&
                                                  State_.Result.Code == ResultCode::ReleaseEngineMissing;
            mPackageJob = 0;
            const bool prompt = PendingDebuggerPrompt_;
            PendingDebuggerPrompt_ = false;
            const bool shouldPromptWorldGraph = mShouldPromptWorldGraph;
            mShouldPromptWorldGraph = false;
            Publish();
            if (shouldPromptWorldGraph == true && State_.Result.Code == ResultCode::GraphUnavailable)
            {
                Q_EMIT WorldGraphUnavailable(mWorldTracePath, mPlayWorldGraph, State_.Result.Message);
            }
            if (shouldOfferReleaseEngine == true)
            {
                Q_EMIT ReleaseEngineOffered(mPackageProfile, mPackageVersion);
            }
            // A failed repair offers the move only when the project's pin check caused the failure.
            if (ciPinOffer.has_value() == true &&
                (State_.Result.Kind == Outcome::Success ||
                 (ciPinOffer->IsAfterFailedVerification == true && State_.Result.Code == ResultCode::ConfigureFailed)))
            {
                Q_EMIT CiPinOffered(ciPinOffer.value());
            }
            if (shouldRepairAgain == true)
            {
                SetupProject(QString(), QString(), false, false);
            }
            if (prompt && Caps().CanBuildDebug && State_.Result.Code == ResultCode::MissingDebugger)
            {
                Q_EMIT DebuggerSetupRequested();
            }
        },
        Qt::QueuedConnection);
}

void EditorController::Publish()
{
    if (PlayState_.Phase == PlayPhase::Stopped || PlayState_.Phase == PlayPhase::Stopping ||
        PlayState_.Phase == PlayPhase::CleanupUnknown)
    {
        Watch_.Stop();
    }
    Watch_.SetBusy(CanBuildReload() == false);
    Q_EMIT StateChanged();
}

QString EditorController::ResolveDescriptorPath() const
{
    return State_.DescriptorPath;
}

void EditorController::OpenProject(const QString& descriptorPath)
{
    if (Caps().CanOpen == false)
    {
        return; // a failed attempt leaves the existing workspace intact
    }
    const QString absolute = QFileInfo(descriptorPath).absoluteFilePath();
    const LoadOutcome outcome = Store_.Load(absolute);
    if (outcome.Ok() == false)
    {
        // Invalid/missing file leaves the previous workspace unchanged and
        // records a useful error as the last result.
        LastResult result;
        result.Kind = Outcome::Failed;
        result.Stage = Phase::Idle;
        result.Code = outcome.Parse.Code;
        result.Message = outcome.Parse.Message;
        State_.Result = result;
        LUDUS_LOG_TEXT(LOG_EDITOR_CTRL, Warning, "open project failed");
        Publish();
        return;
    }

    State_.SetupProblem.clear();
    State_.Document = DocumentState::ProjectLoaded;
    State_.DescriptorPath = absolute;
    State_.SavedDigest = outcome.Digest;
    State_.Saved = outcome.Parse.Descriptor;
    State_.Draft = outcome.Parse.Descriptor;
    State_.HasSaved = true;
    State_.ProjectEpoch += 1;
    ProjectHistory_.Reset();
    State_.DiscoveredTargets.clear();
    State_.DiscoveredPreset.clear();
    State_.Result = LastResult{};
    LUDUS_LOG_TEXT(LOG_EDITOR_CTRL, Info, "opened project (no project code executed)");
    RememberProject();
    scheduleSetupCheck(true);
    Publish();
}

bool EditorController::CloseProject()
{
    if (Caps().CanCloseProject == false || State_.Dirty() || TuningDocumentDirty_)
    {
        return false;
    }
    // Retire project callbacks without recycling job ids or retaining drafts.
    const auto epoch = State_.ProjectEpoch + 1;
    const auto nextJob = State_.NextJob;
    State_ = WorkspaceState{};
    ProjectHistory_.Reset();
    State_.ProjectEpoch = epoch;
    State_.NextJob = nextJob;
    SetupCheckPending_ = false;
    SetupCheckJob_ = 0;
    PendingSetupDetails_.clear();
    PendingCreatedProject_.clear();
    PlayState_ = PlaySnapshot{};
    Watch_.Stop();
    Publish();
    return true;
}

void EditorController::RememberProject()
{
    if (RecentProjects_.Remember({ .DescriptorPath = State_.DescriptorPath, .Name = State_.Saved.Name }) == false)
    {
        LUDUS_LOG_TEXT(LOG_EDITOR_CTRL,
                       Warning,
                       "could not save recent projects; history remains available this session");
    }
}

void EditorController::ClearRecentProjects()
{
    if (Caps().CanOpen == false)
    {
        return;
    }
    if (RecentProjects_.Clear() == false)
    {
        LUDUS_LOG_TEXT(LOG_EDITOR_CTRL, Warning, "could not persist cleared recent projects");
    }
    Publish();
}

void EditorController::RemoveRecentProject(const QString& descriptorPath)
{
    if (Caps().CanOpen == false)
    {
        return;
    }
    if (RecentProjects_.Remove(descriptorPath) == false)
    {
        LUDUS_LOG_TEXT(LOG_EDITOR_CTRL, Warning, "could not persist removed recent project");
    }
    Publish();
}

void EditorController::EditDraft(const ProjectDescriptor& draft, bool shouldMerge)
{
    if (Caps().CanEdit == false)
    {
        return;
    }
    if (ProjectHistory_.Commit(State_.Draft, draft, shouldMerge, GetProjectEditName(State_.Draft, draft)) == false)
    {
        return;
    }
    State_.Draft = draft;
    InvalidateDraftTargets();
    Publish();
}

void EditorController::InvalidateDraftTargets()
{
    // A preset change invalidates the target discovery cache.
    if (State_.DiscoveredPreset != State_.Draft.Preset)
    {
        State_.DiscoveredTargets.clear();
        State_.DiscoveredPreset.clear();
    }
}

bool EditorController::JumpToProjectHistory(foundation::usize cursor)
{
    if (Caps().CanEdit == false || ProjectHistory_.JumpTo(State_.Draft, cursor) == false)
    {
        return false;
    }
    InvalidateDraftTargets();
    Publish();
    return true;
}

const char* GetProjectEditName(const ProjectDescriptor& before, const ProjectDescriptor& after)
{
    const char* nameOrNull = nullptr;
    foundation::int32 changes = 0;
    const auto consider = [&nameOrNull, &changes](bool hasChanged, const char* name) {
        if (hasChanged == true)
        {
            nameOrNull = name;
            ++changes;
        }
    };
    consider(before.Name != after.Name, "Rename Project");
    consider(before.ProviderKind != after.ProviderKind, "Change Project Provider");
    consider(before.SourceDir != after.SourceDir, "Change Source Folder");
    consider(before.Preset != after.Preset, "Change Build Preset");
    consider(before.Target != after.Target, "Change Run Target");
    consider(before.RunCwd != after.RunCwd, "Change Working Folder");
    consider(before.RunArgs != after.RunArgs, "Edit Run Arguments");
    consider(before.HasEngine != after.HasEngine || (before.Engine == after.Engine) == false,
             "Change Engine Requirement");
    consider(before.HasTemplate != after.HasTemplate || (before.Template == after.Template) == false,
             "Change Project Template");
    return changes == 1 && nameOrNull != nullptr ? nameOrNull : "Edit Project Settings";
}

bool EditorController::CanUndoProject() const
{
    return Caps().CanEdit && ProjectHistory_.CanUndo();
}

bool EditorController::CanRedoProject() const
{
    return Caps().CanEdit && ProjectHistory_.CanRedo();
}

void EditorController::UndoProjectEdit()
{
    if (CanUndoProject() && ProjectHistory_.Undo(State_.Draft))
    {
        InvalidateDraftTargets();
        Publish();
    }
}

void EditorController::RedoProjectEdit()
{
    if (CanRedoProject() && ProjectHistory_.Redo(State_.Draft))
    {
        InvalidateDraftTargets();
        Publish();
    }
}

ResultCode EditorController::Save()
{
    if (Saving_ || Caps().CanSave == false)
    {
        return ResultCode::Busy;
    }
    // A save acknowledges only its captured snapshot, including when a storage
    // callback causes another edit. Failure never clears history or the draft.
    ProjectHistory_.BreakGroup();
    const auto snapshot = State_.Draft;
    const auto epoch = State_.ProjectEpoch;
    const auto path = State_.DescriptorPath;
    const auto digest = State_.SavedDigest;
    Saving_ = true;
    const SaveOutcome outcome = Store_.Save(path, snapshot, digest);
    Saving_ = false;
    if (epoch != State_.ProjectEpoch || path != State_.DescriptorPath)
    {
        return ResultCode::Superseded;
    }
    if (outcome.Ok() == false)
    {
        LastResult result;
        result.Kind = Outcome::Failed;
        result.Code = outcome.Code;
        result.Message = outcome.Message;
        State_.Result = result;
        LUDUS_LOG_TEXT(LOG_EDITOR_CTRL, Warning, "save failed; keeping dirty draft and previous saved file");
        Publish();
        return outcome.Code;
    }
    State_.Saved = snapshot;
    State_.SavedDigest = outcome.Digest;
    State_.HasSaved = true;
    State_.Result = LastResult{};
    LUDUS_LOG_TEXT(LOG_EDITOR_CTRL, Info, "saved project");
    RememberProject();
    scheduleSetupCheck();
    Publish();
    return ResultCode::Ok;
}

bool EditorController::Reload()
{
    if (Caps().CanReload == false)
    {
        return false;
    }
    const LoadOutcome outcome = Store_.Load(State_.DescriptorPath);
    if (outcome.Ok() == false)
    {
        LastResult result;
        result.Kind = Outcome::Failed;
        result.Code = outcome.Parse.Code;
        result.Message = outcome.Parse.Message;
        State_.Result = foundation::Move(result);
        Publish();
        return false;
    }
    State_.SavedDigest = outcome.Digest;
    State_.Saved = outcome.Parse.Descriptor;
    State_.Draft = outcome.Parse.Descriptor;
    State_.HasSaved = true;
    State_.Result = LastResult{};
    State_.ProjectEpoch += 1;
    ProjectHistory_.Reset();
    State_.DiscoveredTargets.clear();
    State_.DiscoveredPreset.clear();
    RememberProject();
    scheduleSetupCheck();
    Publish();
    return true;
}

void EditorController::StartJob(ActionKind kind, ToolOperation operation, const ToolLaunch& options)
{
    if (Tool_.Active() || CanStartJob(State_, kind) == false)
    {
        return; // duplicate/invalid starts cannot create a second job
    }
    PendingDebuggerPrompt_ = false;
    mShouldPromptWorldGraph = false;
    PendingSetupDetails_.clear();
    State_ = BeginJob(State_, kind);
    mIsGameWindowLaunch = options.ShouldWaitForGameWindow;
    ScriptCookJob_ = operation == ToolOperation::CookScripts ? State_.ActiveJob : 0;
    ScriptCookOutput_.clear();
    mRenderCallbackJob = operation == ToolOperation::BuildRenderCallbacks ? State_.ActiveJob : 0;
    mRenderCallbackBuild = {};
    if (mRenderCallbackJob != 0)
    {
        appendLogLine(CALLBACK_BUILD_BEGIN);
    }
    SetupCheckJob_ = operation == ToolOperation::ProjectCheck || operation == ToolOperation::ProjectSetup ||
                             operation == ToolOperation::InspectSetup
                         ? State_.ActiveJob
                         : 0;
    if (SetupCheckJob_ != 0)
    {
        State_.SetupStatus = QStringLiteral("Checking selectable CMake presets and local toolchain…");
    }
    if (operation == ToolOperation::ProjectCheck || operation == ToolOperation::ProjectSetup)
    {
        // A new check reports the pin again; a repair replaces the selection.
        State_.EnginePin = EnginePinStatus{};
    }
    Commands_.clear();
    Transitions_.clear();
    LastPid_ = 0;
    Transitions_.append(QString::fromLatin1(PhaseName(State_.OperationPhase)));

    ToolLaunch launch = options;
    launch.PythonPath = Tooling_.PythonPath;
    launch.AdapterPath = Tooling_.AdapterPath;
    launch.ToolingRoot = Tooling_.ToolingRoot;
    if (operation != ToolOperation::ProjectCreate)
    {
        launch.ProjectPath = State_.DescriptorPath;
        launch.ExpectedSha256 = State_.SavedDigest;
    }
    if (operation == ToolOperation::BuildRun)
    {
        PlayState_.StartupError.clear();
        launch.ConfigurationValidator = mConfigurationValidator;
    }
    launch.Operation = operation;
    launch.Job = State_.ActiveJob;
    launch.ShouldEnableHostedCaptureLayer =
        launch.HostedWindowAddress.isEmpty() == false && mIsHostedCaptureLayerEnabled == true;

    if (Tool_.Start(launch) == false)
    {
        LastResult result;
        result.Kind = Outcome::Failed;
        result.Code = ResultCode::Busy;
        result.Message = QStringLiteral("a tool process is already active");
        State_ = ApplyResult(State_, State_.ActiveJob, result);
    }
    Publish();
}

void EditorController::scheduleSetupCheck(bool shouldOfferUpdate)
{
#if defined(Q_OS_WASM)
    SetupCheckPending_ = false;
    State_.SetupStatus = QStringLiteral(
        "Browser workspace: Play Web Sample runs the shipped build. Download edits for a desktop rebuild.");
    return;
#endif
    // Open/Reload remain metadata operations. Queue the trusted read-only check
    // with an epoch guard so a later project switch cannot check the old project.
    SetupCheckPending_ = QFileInfo::exists(Tooling_.AdapterPath);
    State_.SetupStatus = SetupCheckPending_
                             ? QStringLiteral("CMake setup check pending")
                             : QStringLiteral("Setup validation unavailable: managed editor tooling is missing");
    const uint64 epoch = State_.ProjectEpoch;
    QTimer::singleShot(0, this, [this, epoch, shouldOfferUpdate]() {
        if (State_.ProjectEpoch == epoch)
        {
            const bool isPending = SetupCheckPending_;
            SetupCheckPending_ = false;
            if (isPending == true && State_.Saved.Version == 2)
            {
                CheckProjectSetup();
            }
            else if (isPending == true && State_.Saved.ProviderKind == Provider::Cmake && Caps().CanConfigure == true)
            {
                StartJob(ActionKind::Configure, ToolOperation::InspectSetup);
                if (shouldOfferUpdate == true && SetupCheckJob_ != 0)
                {
                    mProjectUpdateEpoch = epoch;
                }
            }
            Publish();
        }
    });
}

void EditorController::MigrateProject(const QString& engineVersion)
{
    if (Caps().CanOpen == false || CanStartJob(State_, ActionKind::ProjectMigrate) == false)
    {
        return;
    }
    ToolLaunch options;
    options.MigrationEngineVersion = engineVersion;
    StartJob(ActionKind::ProjectMigrate, ToolOperation::ProjectMigrate, options);
    if (State_.ActiveAction == ActionKind::ProjectMigrate && State_.ActiveJob != 0)
    {
        mProjectUpdateEpoch = State_.ProjectEpoch;
    }
}

void EditorController::CheckProjectSetup()
{
    if (Caps().CanProjectCheck)
    {
        StartJob(ActionKind::ProjectCheck, ToolOperation::ProjectCheck);
    }
}

void EditorController::ReportProjectSetupProblem(const QString& problem)
{
    if (State_.Document != DocumentState::ProjectLoaded || problem.isEmpty() == true)
    {
        return;
    }
    // A read-only check already in flight may have sampled the tool set before this
    // rendering failure. Its older success must not dismiss the newer repair notice.
    if (SetupCheckJob_ != 0 && State_.ActiveAction != ActionKind::ProjectSetup)
    {
        SetupCheckJob_ = 0;
        PendingSetupDetails_.clear();
    }
    State_.SetupProblem = problem;
    State_.SetupStatus = QStringLiteral("Project setup needs attention: %1").arg(problem);
    Publish();
}

void EditorController::SetupProject(const QString& sdk, const QString& webSdk, bool prepareEngine, bool disableWeb)
{
    if (Caps().CanProjectSetup == false)
    {
        return;
    }
    ToolLaunch options;
    options.SetupSdk = sdk;
    options.SetupWebSdk = webSdk;
    options.PrepareEngine = prepareEngine;
    options.DisableWeb = disableWeb;
    StartJob(ActionKind::ProjectSetup, ToolOperation::ProjectSetup, options);
}

void EditorController::UseEditorEngine()
{
    // Build and install this editor's engine, select it in .ludus/local.json and
    // verify the project. Saved browser setup is kept (empty web SDK, not disabled).
    SetupProject(QString(), QString(), true, false);
}

void EditorController::PinCi(const CiPinOffer& offer)
{
    if (offer.Files.isEmpty() == true)
    {
        return;
    }
    if (Caps().CanProjectSetup == false)
    {
        Q_EMIT CiPinFinished(false,
                             QStringLiteral("The CI pin was not moved: save the project and wait for the running job "
                                            "to finish, then choose Use this editor's engine again."));
        return;
    }
    ToolLaunch options;
    options.CiPin = offer;
    StartJob(ActionKind::ProjectCiPin, ToolOperation::ProjectCiPin, options);
    if (State_.ActiveAction == ActionKind::ProjectCiPin && State_.ActiveJob != 0)
    {
        mCiPinJob = State_.ActiveJob;
        mShouldRepairAfterCiPin = offer.IsAfterFailedVerification;
        mPendingCiPinDetails.clear();
        return;
    }
    // The adapter did not start: report it where the move was confirmed.
    Q_EMIT CiPinFinished(false, State_.Result.Message);
}

void EditorController::CreateProject(const ProjectCreationOptions& creation)
{
    if (Caps().CanProjectCreate == false)
    {
        return;
    }
#if defined(Q_OS_WASM)
    // A browser session cannot run the tool adapter: render the bundled template into the session filesystem.
    // Engine selection, setup and the first build happen in the desktop editor after download.
    QString descriptor;
    QString problem;
    if (CreateEditorProjectFromTemplate(creation.Name, creation.Destination, descriptor, problem) == false)
    {
        LastResult result;
        result.Kind = Outcome::Failed;
        result.Stage = Phase::Idle;
        result.Code = ResultCode::InvalidProject;
        result.Message = problem;
        State_.Result = result;
        Publish();
        return;
    }
    OpenProject(descriptor);
    return;
#endif
    ToolLaunch options;
    options.ProjectPath = QFileInfo(creation.Destination).absoluteFilePath();
    options.ProjectName = creation.Name;
    options.SetupSdk = creation.Sdk;
    options.PrepareEngine = creation.PrepareEngine;
    options.ShouldAddGitHubCi = creation.ShouldAddGitHubCi;
    options.Platforms = creation.Platforms;
    options.ProjectTemplate = creation.Template;
    PendingCreatedProject_ = options.ProjectPath;
    StartJob(ActionKind::ProjectCreate, ToolOperation::ProjectCreate, options);
}

void EditorController::Configure()
{
    if (Caps().CanConfigure)
    {
        StartJob(ActionKind::Configure, ToolOperation::Configure);
    }
}
void EditorController::Build()
{
    if (Caps().CanBuild)
    {
        StartJob(ActionKind::Build, ToolOperation::Build);
    }
}
void EditorController::BuildRun(const QString& hostedWindowAddress, bool shouldWaitForGameWindow)
{
    if (Caps().CanBuildRun)
    {
        ToolLaunch options;
        options.HostedWindowAddress = hostedWindowAddress;
        options.ShouldWaitForGameWindow = shouldWaitForGameWindow && hostedWindowAddress.isEmpty() == true;
        StartJob(ActionKind::BuildRun, ToolOperation::BuildRun, options);
    }
}

void EditorController::SetHostedCaptureLayer(bool isEnabled) noexcept
{
    mIsHostedCaptureLayerEnabled = isEnabled;
}

bool EditorController::CanPlayWorld() const
{
    return Tool_.Active() == false && Play_.Active() == false && GenerationJob_ == false &&
           PlayState_.Phase == PlayPhase::Stopped && CanStartJob(State_, ActionKind::PlayWorld);
}

void EditorController::PlayWorld(const ToolLaunch& launch)
{
    if (CanPlayWorld() == true)
    {
        mWorldTracePath = launch.WorldPath;
        mPlayWorldGraph = launch.WorldGraph;
        StartJob(ActionKind::PlayWorld, ToolOperation::PlayWorld, launch);
    }
}

bool EditorController::IsRuntimeReady() const noexcept
{
    return mReadyRuntimeJob != 0 && mReadyRuntimeJob == State_.ActiveJob;
}

bool EditorController::IsGameWindowLaunch() const noexcept
{
    return State_.ActiveAction == ActionKind::BuildRun && mIsGameWindowLaunch == true;
}

void EditorController::BuildDebug(const QString& debugger, bool setup)
{
    if (Caps().CanBuildDebug == false)
    {
        return;
    }
    ToolLaunch options;
    options.DebuggerPath = debugger;
    options.SetupDebugger = setup;
    StartJob(ActionKind::BuildDebug, ToolOperation::BuildDebug, options);
}

void EditorController::SetupRelease(const QString& platform, const QString& itchTarget)
{
    if (Caps().CanReleaseInit == false)
    {
        return;
    }
    ToolLaunch options;
    options.ReleasePlatform = platform;
    options.ItchTarget = itchTarget;
    StartJob(ActionKind::ReleaseInit, ToolOperation::ReleaseInit, options);
}

void EditorController::ChangePlatforms(const QStringList& platforms)
{
    if (Caps().CanChangePlatforms == false || platforms.isEmpty() == true)
    {
        return;
    }
    ToolLaunch options;
    options.Platforms = platforms;
    StartJob(ActionKind::ProjectPlatforms, ToolOperation::ProjectPlatforms, options);
    if (State_.ActiveAction == ActionKind::ProjectPlatforms && State_.ActiveJob != 0)
    {
        mPlatformsJob = State_.ActiveJob;
        mPendingPlatformDetails.clear();
        return;
    }
    // The adapter did not start: report it where the change was requested.
    Q_EMIT PlatformsChangeFinished(false, State_.Result.Message);
}

void EditorController::PackageRelease(const QString& profile,
                                      const QString& version,
                                      const QString& sdk,
                                      bool shouldPrepareEngine)
{
    if (Caps().CanPackage == false)
    {
        return;
    }
    ToolLaunch options;
    options.ReleaseProfile = profile;
    options.ReleaseVersion = version;
    options.ReleaseSdk = sdk;
    options.PrepareEngine = shouldPrepareEngine;
    options.EditorExecutable = Tooling_.EditorExecutablePath.isEmpty() == true ? QCoreApplication::applicationFilePath()
                                                                               : Tooling_.EditorExecutablePath;
    StartJob(ActionKind::Package, ToolOperation::Package, options);
    if (State_.ActiveAction == ActionKind::Package && State_.ActiveJob != 0)
    {
        mPackageJob = State_.ActiveJob;
        mPackageProfile = profile;
        mPackageVersion = version;
    }
}

void EditorController::Stop()
{
    Watch_.Stop();
    if (Play_.Active() && TuningDocumentDirty_ &&
        (PlayState_.Phase == PlayPhase::Stopped || PlayState_.Phase == PlayPhase::Starting))
    {
        PlayState_.Message = QStringLiteral("Save or discard the tuning draft before closing Play");
        Publish();
        return;
    }
    if (Play_.Active() && (PlayState_.Phase == PlayPhase::Running || PlayState_.Phase == PlayPhase::Paused ||
                           (PlayState_.Phase == PlayPhase::CleanupUnknown && Play_.CanBeginSession())))
    {
        PlayState_.Phase = PlayPhase::Stopping;
        const auto request = NextPlayRequest();
        if (Play_.Send({{QStringLiteral("type"), QStringLiteral("command")},
                        {QStringLiteral("request"), request},
                        {QStringLiteral("command"),
                         QJsonObject{{QStringLiteral("command"), QStringLiteral("Stop")}}}}) == false)
        {
            PlayState_.Phase = PlayPhase::CleanupUnknown;
            PlayState_.Message = QStringLiteral("Stop could not be queued; inspect Play status");
        }
    }
    else if (GenerationJob_ || Play_.Active())
    {
        PlayState_.Phase = PlayPhase::Stopping;
        Play_.Close();
    }
    if (State_.ActiveJob == 0)
    {
        Publish();
        return;
    }
    // Latch stop first so a late success cannot launch; the latched state wins
    // even before the adapter acknowledges.
    State_ = LatchStop(State_);
    Tool_.Cancel();
    Publish();
}

void EditorController::ClearOutput()
{
    Log_.Clear();
    Publish();
}

void EditorController::appendLogLine(const char* line)
{
    const bool isLineStart =
        Log_.Blocks().isEmpty() == true || Log_.Blocks().last().endsWith(QLatin1Char('\n')) == true;
    Log_.Append(OutputStream::Stdout,
                (isLineStart == true ? QString() : QStringLiteral("\n")) + QLatin1StringView(line) + QLatin1Char('\n'));
}

void EditorController::AppendNativeDebuggerOutput(const QString& text, bool isError)
{
    if (text.isEmpty() == false)
    {
        Log_.Append(isError == true ? OutputStream::Stderr : OutputStream::Stdout, text);
        Publish();
    }
}

bool EditorController::RequestClose()
{
    if (Caps().CanCloseImmediately)
    {
        return true;
    }
    // Busy: begin asynchronous cancellation; the window closes only after the
    // controller confirms cleanup (handled when the terminal result arrives).
    Stop();
    return false;
}

void EditorController::RecordCommand(const QString& stage, const QStringList& argv, const QString& cwd)
{
    if (Commands_.size() >= 8)
    {
        return; // bounded: retain at most eight command records per job
    }
    CommandRecord record;
    record.Stage = stage;
    record.Argv = argv;
    record.Cwd = cwd;
    Commands_.append(record);
}

void EditorController::OnToolEvent(const ProtocolEvent& event)
{
    // Ignore events for a retired/non-current job (stale callbacks).
    if (event.Job != State_.ActiveJob && event.Kind != ProtocolEvent::Type::Error)
    {
        return;
    }

    switch (event.Kind)
    {
        case ProtocolEvent::Type::Ready:
            break;
        case ProtocolEvent::Type::Phase: {
            const Phase before = State_.OperationPhase;
            State_ = ApplyPhaseEvent(State_, event.Job, PhaseFromStage(event.Stage), /*runtimeConfirmed=*/false);
            if (State_.OperationPhase != before && Transitions_.size() < 256)
            {
                Transitions_.append(QString::fromLatin1(PhaseName(State_.OperationPhase)));
            }
            break;
        }
        case ProtocolEvent::Type::Command:
            RecordCommand(event.Stage, event.Argv, event.Cwd);
            break;
        case ProtocolEvent::Type::Targets:
            // Target discovery never changes the document silently; it only updates
            // the discovery cache for the current preset.
            State_.DiscoveredTargets = event.Targets;
            State_.DiscoveredPreset = event.Preset;
            break;
        case ProtocolEvent::Type::Output:
            if (event.Job == ScriptCookJob_ && event.Stream == ProtocolEvent::OutputStreamTag::Stderr)
            {
                constexpr qsizetype MAX_SCRIPT_COOK_OUTPUT_UNITS = qsizetype{256} * 1024;
                ScriptCookOutput_ += event.Text.left(MAX_SCRIPT_COOK_OUTPUT_UNITS - ScriptCookOutput_.size());
            }
            if (event.Job == mRenderCallbackJob)
            {
                constexpr qsizetype MAX_CALLBACK_OUTPUT_UNITS = qsizetype{512} * 1024;
                mRenderCallbackBuild.Output +=
                    event.Text.left(MAX_CALLBACK_OUTPUT_UNITS - mRenderCallbackBuild.Output.size());
            }
            Log_.Append(event.Stream == ProtocolEvent::OutputStreamTag::Stderr ? OutputStream::Stderr
                                                                               : OutputStream::Stdout,
                        event.Text);
            if (State_.ActiveAction == ActionKind::PlayWorld && event.Stage == QStringLiteral("running") &&
                event.Stream == ProtocolEvent::OutputStreamTag::Stdout && State_.StopLatched == false)
            {
                Q_EMIT WorldPlayTraceOutput(event.Text);
            }
            break;
        case ProtocolEvent::Type::StartupRecooked:
            Q_EMIT StartupRecooked();
            break;
        case ProtocolEvent::Type::RuntimeStarted: {
            LastPid_ = event.Pid;
            const Phase before = State_.OperationPhase;
            State_ = ApplyPhaseEvent(State_, event.Job, Phase::Running, /*runtimeConfirmed=*/true);
            if (State_.OperationPhase != before && Transitions_.size() < 256)
            {
                Transitions_.append(QString::fromLatin1(PhaseName(State_.OperationPhase)));
            }
            break;
        }
        case ProtocolEvent::Type::RuntimeReady:
            if (event.Job == State_.ActiveJob && State_.StopLatched == false)
            {
                if (State_.ActiveAction == ActionKind::PlayWorld && mReadyRuntimeJob != event.Job)
                {
                    Q_EMIT WorldPlayTraceStarted(mWorldTracePath);
                }
                mReadyRuntimeJob = event.Job;
            }
            break;
        case ProtocolEvent::Type::DebuggerStarted: {
            LastPid_ = event.Pid;
            State_ = ApplyDebuggerStarted(State_, event.Job);
            if (Transitions_.size() < 256)
            {
                Transitions_.append(QString::fromLatin1(PhaseName(State_.OperationPhase)));
            }
            break;
        }
        case ProtocolEvent::Type::SetupDetails:
            if (event.Job == SetupCheckJob_ && State_.StopLatched == false)
            {
                PendingSetupDetails_ = event.Text;
            }
            else if (event.Job == mPlatformsJob && mPlatformsJob != 0)
            {
                mPendingPlatformDetails = event.Text;
            }
            else if (event.Job == mCiPinJob && mCiPinJob != 0)
            {
                mPendingCiPinDetails = event.Text;
            }
            break;
        case ProtocolEvent::Type::CiPinOffer:
            if (event.Job == State_.ActiveJob && State_.ActiveAction == ActionKind::ProjectSetup &&
                State_.StopLatched == false)
            {
                mPendingCiPinOffer = event.CiPin;
            }
            break;
        case ProtocolEvent::Type::EnginePin:
            if (event.Job == SetupCheckJob_ && State_.StopLatched == false)
            {
                State_.EnginePin = event.Pin;
            }
            break;
        case ProtocolEvent::Type::Generation:
            if (GenerationJob_ && State_.StopLatched == false)
            {
                PublishedGeneration_ = event.GenerationPath;
            }
            break;
        case ProtocolEvent::Type::RenderCallbacks:
            if (event.Job == mRenderCallbackJob && State_.StopLatched == false)
            {
                mRenderCallbackBuild.Build = event.Callbacks;
            }
            break;
        case ProtocolEvent::Type::Result: {
            if (State_.ActiveAction == ActionKind::PlayWorld && mReadyRuntimeJob == event.Job)
            {
                Q_EMIT WorldPlayTraceEnded();
            }
            LastResult result;
            result.Stage = State_.OperationPhase;
            if (event.Outcome == QStringLiteral("success"))
            {
                result.Kind = Outcome::Success;
            }
            else if (event.Outcome == QStringLiteral("cancelled"))
            {
                result.Kind = Outcome::Cancelled;
            }
            else
            {
                result.Kind = Outcome::Failed;
            }
            result.Code = event.Code;
            result.Message = event.Message;
            result.ExitCode = event.ExitCode;
            result.Signal = event.Signal;
            result.CleanupConfirmed = event.CleanupConfirmed;
            if (result.Code == ResultCode::GameWindowMissing)
            {
                Log_.Append(OutputStream::Stderr, result.Message + QLatin1Char('\n'));
            }
            if (event.CleanupConfirmed == false)
            {
                result.Kind = Outcome::CleanupUnknown;
            }
            mShouldPromptWorldGraph = State_.ActiveAction == ActionKind::PlayWorld && State_.StopLatched == false &&
                                      result.Kind == Outcome::Failed && result.Code == ResultCode::GraphUnavailable;
            PendingDebuggerPrompt_ = State_.ActiveAction == ActionKind::BuildDebug && State_.StopLatched == false &&
                                     result.Kind == Outcome::Failed && result.Code == ResultCode::MissingDebugger &&
                                     result.CleanupConfirmed;
            if (event.Job == SetupCheckJob_)
            {
                State_.SetupStatus =
                    result.Kind == Outcome::Success
                        ? QStringLiteral("CMake setup ready: %1")
                              .arg(PendingSetupDetails_.isEmpty() ? result.Message : PendingSetupDetails_)
                        : QStringLiteral("CMake setup needs attention: %1").arg(result.Message);
                if (result.Kind == Outcome::Success && State_.StopLatched == false)
                {
                    State_.SetupProblem.clear();
                }
                else if (result.Kind == Outcome::Failed || result.Kind == Outcome::CleanupUnknown)
                {
                    State_.SetupProblem = result.Message.isEmpty() == true ? State_.SetupStatus : result.Message;
                }
                SetupCheckJob_ = 0;
                PendingSetupDetails_.clear();
            }
            const bool isScriptCook = event.Job == ScriptCookJob_ && State_.StopLatched == false;
            ScriptCookJob_ = 0;
            State_ = ApplyResult(State_, event.Job, result);
            if (isScriptCook == true && (result.Kind == Outcome::Success || result.Kind == Outcome::Failed))
            {
                Q_EMIT ScriptCookDiagnosticsReady(ScriptCookOutput_, result.Kind == Outcome::Success);
            }
            ScriptCookOutput_.clear();
            if (event.Job == mRenderCallbackJob)
            {
                finishRenderCallbackBuild(result);
            }
            if (GenerationJob_)
            {
                GenerationJob_ = false;
                if (result.Kind == Outcome::Success && PlayState_.Phase != PlayPhase::Stopping &&
                    PublishedGeneration_.isEmpty() == false)
                {
                    ActivateGeneration(PublishedGeneration_);
                }
                else if (Play_.Active() == false)
                {
                    PlayState_.Phase = result.CleanupConfirmed ? PlayPhase::Stopped : PlayPhase::CleanupUnknown;
                }
                PublishedGeneration_.clear();
            }
            break;
        }
        case ProtocolEvent::Type::Error: {
            LastResult result;
            result.Stage = State_.OperationPhase;
            result.Kind = event.Code == ResultCode::CleanupUnknown ? Outcome::CleanupUnknown : Outcome::Failed;
            result.Code = event.Code;
            result.Message = event.Message;
            result.CleanupConfirmed = event.Code != ResultCode::CleanupUnknown;
            if (SetupCheckJob_ != 0)
            {
                State_.SetupStatus = QStringLiteral("CMake setup validation unavailable: %1").arg(event.Message);
                State_.SetupProblem = State_.SetupStatus;
                SetupCheckJob_ = 0;
                PendingSetupDetails_.clear();
            }
            if (State_.ActiveJob != 0)
            {
                State_ = ApplyResult(State_, State_.ActiveJob, result);
            }
            else
            {
                State_.Result = foundation::Move(result);
            }
            if (mRenderCallbackJob != 0)
            {
                finishRenderCallbackBuild(State_.Result);
            }
            GenerationJob_ = false;
            if (Play_.Active() == false && PlayState_.Phase != PlayPhase::Stopped)
            {
                PlayState_.Phase = event.CleanupConfirmed ? PlayPhase::Stopped : PlayPhase::CleanupUnknown;
            }
            break;
        }
    }
    Publish();
}

QString EditorController::JobDetails() const
{
    // Bounded, telemetry-free record: descriptor digest, provider/preset/target,
    // argv/cwd per stage, job id, transitions, last exit/signal/result, cleanup
    // status. No environment dump or upload (design section 10).
    QString out;
    out += QStringLiteral("job: %1\n").arg(State_.ActiveJob, 16, 16, QLatin1Char('0'));
    out += QStringLiteral("descriptor_digest: %1\n").arg(State_.SavedDigest);
    out += QStringLiteral("play_epoch: %1\nplay_session: %2\nplay_generation: %3\nplay_status: %4\n")
               .arg(PlayState_.Epoch, 16, 16, QLatin1Char('0'))
               .arg(PlayState_.Session, PlayState_.Generation, PlayState_.Message);
    out += QStringLiteral("play_details: %1\n")
               .arg(QString::fromUtf8(QJsonDocument(PlayState_.HostStatus).toJson(QJsonDocument::Compact)));
    out += QStringLiteral("play_host_pid: %1\nplay_sdk_identity: %2\nplay_host_cwd: %3\n")
               .arg(PlayState_.HostPid)
               .arg(PlayState_.SdkIdentity, PlayState_.HostCwd);
    for (const auto& argument : PlayState_.HostArgv)
    {
        out += QStringLiteral("play_host_argv: %1\n").arg(argument);
    }
    out += QStringLiteral("provider: %1\n")
               .arg(State_.Saved.ProviderKind == Provider::Ludus ? QStringLiteral("ludus") : QStringLiteral("cmake"));
    out += QStringLiteral("preset: %1\n").arg(State_.Saved.Preset);
    out += QStringLiteral("target: %1\n").arg(State_.Saved.Target);
    out += QStringLiteral("transitions: %1\n").arg(Transitions_.join(QStringLiteral(" -> ")));
    for (const CommandRecord& record : Commands_)
    {
        out += QStringLiteral("command[%1] cwd=%2\n").arg(record.Stage, record.Cwd);
        for (const QString& arg : record.Argv)
        {
            out += QStringLiteral("  argv: %1\n").arg(arg);
        }
    }
    if (LastPid_ != 0)
    {
        out += QStringLiteral("runtime_pid: %1\n").arg(LastPid_);
    }
    out += QStringLiteral("last_result: %1 (%2)\n")
               .arg(QString::fromLatin1(ResultCodeName(State_.Result.Code)), State_.Result.Message);
    if (State_.Result.ExitCode.has_value())
    {
        out += QStringLiteral("exit_code: %1\n").arg(State_.Result.ExitCode.value());
    }
    if (State_.Result.Signal.has_value())
    {
        out += QStringLiteral("signal: %1\n").arg(State_.Result.Signal.value());
    }
    out += QStringLiteral("cleanup_confirmed: %1\n")
               .arg(State_.Result.CleanupConfirmed ? QStringLiteral("true") : QStringLiteral("false"));
    out += QStringLiteral("dropped_output_blocks: %1\n").arg(Log_.DroppedBlocks());
    out += QStringLiteral("dropped_output_bytes: %1\n").arg(Log_.DroppedBytes());
    // Bound the whole record to 1 MiB.
    if (static_cast<usize>(out.toUtf8().size()) > usize{1} * 1024u * 1024u)
    {
        out.truncate(foundation::isize{1024} * 1024);
        out += QStringLiteral("\n[... job details truncated ...]\n");
    }
    return out;
}

} // namespace ludus::editor
