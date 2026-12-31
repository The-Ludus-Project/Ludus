#pragma once

// ToolProcess: owns one QProcess running the Python editor_tool adapter and the
// private version-1 JSON-lines control protocol (design.md sections 8, 10).
//
// Private editor header (not installed). It uses only QProcess's asynchronous
// surface (started/readyRead/finished/errorOccurred) and timers: no
// waitForStarted/waitForFinished, no startDetached, and the destructor is never
// used as a cancellation mechanism. One request per process; cancellation and
// output-credit are sent on the still-open stdin pipe.

#include "internal/engine_pin.h"
#include "internal/project_descriptor.h"

#include <ludus/foundation/base/types.h>

#include <QObject>
#if !defined(Q_OS_WASM)
#    include <QProcess>
#endif
#include <QString>
#include <QStringList>
#include <QTimer>

#include <optional>

namespace ludus::editor
{
using foundation::uint64;
using foundation::usize;

// The operation a job performs. Matches the protocol `operation` field.
enum class ToolOperation : foundation::uint8
{
    Configure,
    Build,
    BuildRun,
    PlayWorld,
    BuildDebug,
    ProjectCheck,
    ProjectSetup,
    ProjectMigrate,
    ProjectCreate,
    ReleaseInit,
    Package,
    BuildGeneration,
    BuildRenderCallbacks,
    CookScripts,
    InspectSetup,
    ProjectPlatforms,
    ProjectCiPin,
};

[[nodiscard]] const char* ToolOperationName(ToolOperation op) noexcept;

#if !defined(Q_OS_WASM)
/// Last allowlisted tool failure on the calling Editor thread. Later successes leave it intact.
struct ToolFailure
{
    ToolOperation Operation = ToolOperation::Configure;
    uint64 Attempt = 0;
    bool HasFailure = false;
};

[[nodiscard]] ToolFailure GetLastToolFailure() noexcept;
#endif

/// The World or scene, graph and configuration that a callback build serves.
struct RenderCallbackTarget final
{
    /// "world" or "scene".
    QString Kind;
    /// Project-relative World or scene.
    QString Path;
    QString Graph;
    QString Configuration;
};

/// A published callback preview build with the time of each step.
struct RenderCallbackBuild final
{
    /// Absolute generation directory with manifest.json and both programs.
    QString Directory;
    /// Whether equal programs were already published.
    bool IsReused = false;
    /// Whether the build tree had no earlier result.
    bool IsCold = false;
    foundation::int32 ConfigureMilliseconds = 0;
    foundation::int32 BuildMilliseconds = 0;
};

// Parsed protocol events surfaced to the controller. Raw bytes never reach the
// controller; ToolProcess owns framing/decoding/bounds.
struct ProtocolEvent
{
    enum class Type : foundation::uint8
    {
        Ready,
        Phase,
        Command,
        Targets,
        Output,
        StartupRecooked,
        RuntimeStarted,
        /// The built-in player presented its first frame and takes input (PlayWorld only).
        RuntimeReady,
        DebuggerStarted,
        Generation,
        /// A callback preview build was published (BuildRenderCallbacks only).
        RenderCallbacks,
        SetupDetails,
        EnginePin,
        /// After "Use this editor's engine": the CI pin move to offer (ProjectSetup only).
        CiPinOffer,
        Result,
        Error, // local framing/protocol error (not from the adapter)
    };

    enum class OutputStreamTag : foundation::uint8
    {
        Stdout,
        Stderr,
    };

    Type Kind = Type::Error;
    uint64 Job = 0;
    QString Stage;
    // Command
    QStringList Argv;
    QString Cwd;
    // Targets
    QStringList Targets;
    QString Preset;
    // Output
    OutputStreamTag Stream = OutputStreamTag::Stdout;
    QString Text;
    uint64 EndOffset = 0;
    // RuntimeStarted
    qint64 Pid = 0;
    QString Executable;
    QString GenerationPath;
    // RenderCallbacks
    RenderCallbackBuild Callbacks;
    // EnginePin
    EnginePinStatus Pin;
    // CiPinOffer
    CiPinOffer CiPin;
    // Result
    QString Outcome; // success/failed/cancelled
    ResultCode Code = ResultCode::Ok;
    QString Message;
    bool CleanupConfirmed = false;
    std::optional<foundation::int32> ExitCode;
    std::optional<foundation::int32> Signal;
};

// Launch parameters for a single tool run.
struct ToolLaunch
{
    QString PythonPath;     // absolute managed interpreter
    QString AdapterPath;    // absolute editor_tool.py in the trusted tooling root
    QString ToolingRoot;    // absolute tooling checkout
    QString ProjectPath;    // absolute descriptor path
    QString ExpectedSha256; // digest of the clean saved descriptor
    ToolOperation Operation = ToolOperation::Configure;
    QString DebuggerPath;
    bool SetupDebugger = false;
    QString MigrationEngineVersion;
    QString SetupSdk;
    QString SetupWebSdk;
    QString ProjectName;
    QString ProjectTemplate;
    bool PrepareEngine = false;
    bool DisableWeb = false;
    /// ProjectCreate only: also generate the GitHub Actions build/test workflow.
    bool ShouldAddGitHubCi = false;
    /// ProjectCreate (optional) and ProjectPlatforms: the native target platforms to record, such as linux-x64.
    QStringList Platforms;
    /// ProjectCiPin: the offer the user confirmed, echoed back so the tooling changes exactly those files.
    CiPinOffer CiPin;
    QString ReleasePlatform;
    QString ItchTarget;
    QString ReleaseProfile;
    QString ReleaseVersion;
    QString ReleaseSdk;
    QString ConfigurationValidator;
    QString EditorExecutable;
    QString BuiltInPlayer;
    QString WorldPath;
    QString SpawnEntity;
    /// PlayWorld: optional absolute path to an applied World draft JSON file used instead of the saved World file.
    QString WorldDraftPath;
    /// PlayWorld: optional absolute `.luplay` path where preparation writes the snapshot so Restart can reuse it.
    QString SnapshotOutputPath;
    /// PlayWorld: when true, launch SnapshotOutputPath directly without preparing again.
    bool ShouldReuseSnapshot = false;
    /// PlayWorld: when true, prepare SnapshotOutputPath and stop before launching the player.
    bool IsPrepareOnly = false;
    /// BuildRun and PlayWorld: the game's hosted-window channel address (Play in the editor viewport).
    /// Empty launches the game in its own window. Sent only to the adapter, never logged.
    QString HostedWindowAddress;
    /// Standalone macOS Launch waits for a visible window from the game process.
    bool ShouldWaitForGameWindow = false;
    /// With HostedWindowAddress: start the game with Metal's capture layer, so the editor can
    /// capture its frames (docs/architecture/editor-gui-systems.md, "Hosted capture").
    bool ShouldEnableHostedCaptureLayer = false;
    /// PlayWorld in its own window only: an existing directory the player captures its next playable
    /// frame into before it exits (the standalone capture fallback). Empty plays normally.
    QString CaptureNextFrameDirectory;
    QString SkyControlDirectory;
    /// PlayWorld: an explicit graph choice for this run, such as the one-run engine:raster. Empty plays the World's
    /// bound default (docs/architecture/playable-world-workflow.md, "Play a World with its bound render graph").
    QString WorldGraph;
    /// PlayWorld with WorldGraph: its configuration; empty follows the binding's selection rules.
    QString WorldGraphConfiguration;
    /// BuildRenderCallbacks: the target whose callbacks are built.
    RenderCallbackTarget Callbacks;
    uint64 Job = 0; // 16-hex-encoded on the wire
};

class ToolProcess : public QObject
{
    Q_OBJECT
public:
    explicit ToolProcess(QObject* parent = nullptr);
    ~ToolProcess() override;

    // Fixed protocol/credit bounds (design section 10).
    static constexpr usize OutputCreditWindow = usize{256} * 1024u; // encoded bytes
    static constexpr usize MaxProtocolLine = usize{256} * 1024u;    // including framing
    static constexpr usize MaxFramingBacklog = usize{2} * 1024u * 1024u;
    static constexpr int ReadyTimeoutMs = 5000;

    // Start the adapter and send exactly one request after it reports ready.
    // Returns false if a process is already active (one request per process).
    bool Start(const ToolLaunch& launch);

    // Latch cancellation and write a single idempotent cancel control message on
    // the open stdin pipe. Safe to call repeatedly. Never retries build/run.
    void Cancel();

    // True from Start() until the terminal result is delivered and the process
    // has finished and streams are drained.
    [[nodiscard]] bool Active() const noexcept
    {
        return Active_;
    }

    [[nodiscard]] uint64 Job() const noexcept
    {
        return Job_;
    }

Q_SIGNALS:
    // One parsed event. Controller binds this to its QObject context and tags
    // handling with the job id.
    void Event(const ProtocolEvent& event);
    void Finished();

#if !defined(Q_OS_WASM)
private Q_SLOTS:
    void OnStarted();
    void OnStdout();
    void OnStderr();
    void OnFinished(int exitCode, QProcess::ExitStatus status);
    void OnErrorOccurred(QProcess::ProcessError error);
    void OnReadyTimeout();

private:
    void SendRequest();
    void SendCancellation();
    void SendControl(const QByteArray& jsonLine);
    void ConsumeFrames();
    bool DispatchFrame(const QByteArray& line);
    void FailProtocol(const QString& message);
    void AcknowledgeCredit();
    void Finish();

    QProcess Process_;
    QTimer ReadyTimer_;
    ToolLaunch Launch_;
    uint64 Job_ = 0;
#else
private:
    uint64 Job_ = 0;
#endif

    bool Active_ = false;
    bool ReadyReceived_ = false;
    bool RequestSent_ = false;
    bool CancelLatched_ = false;
    bool TerminalDelivered_ = false;

    QByteArray StdoutBacklog_; // undecoded protocol stream (JSON lines)
    usize StderrBytes_ = 0;    // bounded adapter diagnostics counter

    // Output-credit accounting as nonwrapping totals (design section 8).
    uint64 OutputBytesSeen_ = 0;         // cumulative encoded output bytes seen
    uint64 OutputBytesAcknowledged_ = 0; // last acknowledged boundary
    uint64 ControlBytesSeen_ = 0;        // aggregate control-event bytes (<= 1 MiB)
};

} // namespace ludus::editor
