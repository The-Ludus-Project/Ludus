#pragma once

// Play on Device Editor integration (#3613): local developer preferences, frozen viewport/graph snapshot
// validation, CLI argument construction and cancellable orchestration of `ludus_tools device prepare` and
// `scripts/python/mobile_deploy.py`. Private editor header (not installed).
//
// Device selection and signing stay in local QSettings only; ludus.start.json, authored Worlds, render graphs
// and undo history are never changed. See docs/architecture/playable-world-workflow.md#play-on-device.

#include "internal/device_demo_graph_state.h"
#include "internal/device_world_capture.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

QT_BEGIN_NAMESPACE
class QProcess;
class QSettings;
class QTimer;
QT_END_NAMESPACE

namespace ludus::editor
{
class WorldDocument;

/// QSettings group that holds developer-local Play on Device choices (never committed to a project).
inline constexpr const char* PLAY_ON_DEVICE_SETTINGS_GROUP = "playOnDevice";
/// Default project-relative output directory for prepared demo trees (separate from out/render-graph/).
inline constexpr const char* PLAY_ON_DEVICE_OUTPUT_RELATIVE_PATH = "out/play-on-device";
/// Exit status returned by mobile_deploy.py when the installed revision on the device is uncertain.
inline constexpr int PLAY_ON_DEVICE_EXIT_UNKNOWN = 5;
/// Exit status returned by mobile_deploy.py when a required host tool is missing.
inline constexpr int PLAY_ON_DEVICE_EXIT_TOOL_MISSING = 3;
/// Exit status returned by mobile_deploy.py when device, pairing, lock or signing blocks progress.
inline constexpr int PLAY_ON_DEVICE_EXIT_BLOCKED = 4;
/// Exit status returned by mobile_deploy.py and device prepare when cancelled.
inline constexpr int PLAY_ON_DEVICE_EXIT_CANCELLED = 130;

/// Platform of a selected device. Its handle names it: mobile_deploy.py prefixes every Android handle.
enum class PlayOnDevicePlatform : foundation::uint8
{
    Ios,
    Android,
};
/// Return the platform of a `mobile_deploy.py` device handle; anything but an Android handle is an Apple device.
[[nodiscard]] PlayOnDevicePlatform GetPlayOnDevicePlatform(const QString& deviceHandle);

/// Developer-local setup and last verified demo summary stored in QSettings.
struct PlayOnDeviceSettings final
{
    QString DeviceHandle;
    QString ProfilePath;
    /// Built iPad player (.app). Kept apart from the Android player, so changing the device keeps both choices.
    QString PlayerAppPath;
    /// Built Android player (.apk).
    QString AndroidPlayerPath;
    QString BundleId;
    QString OutputDirectory;
    QString LastDemoIdentity;
    QString LastDemoWorld;
    QString LastDemoGraph;
    QString LastDemoConfiguration;
    QString LastDemoRevision;
    QString LastVerifiedAt;

    [[nodiscard]] PlayOnDevicePlatform GetPlatform() const;
    /// The player of the selected device's platform.
    [[nodiscard]] QString GetPlayerPath() const;
    [[nodiscard]] friend bool operator==(const PlayOnDeviceSettings&, const PlayOnDeviceSettings&) = default;
};

/// One connected device reported by `mobile_deploy.py --json devices`.
struct PlayOnDeviceDevice final
{
    QString Handle;
    /// `iOS` or `Android`.
    QString Platform;
    QString MarketingName;
    QString Model;
    QString OsVersion;
    bool IsReady = false;
    QStringList Problems;

    [[nodiscard]] QString DescribeDisplay() const;
    [[nodiscard]] friend bool operator==(const PlayOnDeviceDevice&, const PlayOnDeviceDevice&) = default;
};

/// Parsed JSON event line emitted by `mobile_deploy.py --json`.
struct PlayOnDeviceEvent final
{
    bool IsStage = false;
    bool IsResult = false;
    QString Stage;
    QString Status;
    QString Message;
    QString Reason;
    QString Repair;
    QString Build;
    QString Launch;
    QString DemoPackage;
    QString DemoGraph;
    QString Retained;
    QString InstallChange;
    QString LaunchChange;
    foundation::float64 Seconds = 0.0;
};

/// Parsed result returned by `python -m ludus_tools --json device prepare`.
struct PlayOnDevicePreparedResult final
{
    QString Identity;
    QString PackagePath;
    QString PreviousIdentity;
    QString Target;
    QString WorldPath;
    bool HasAppliedEdits = false;
    QString GraphManifest;
    QString Configuration;
    QString Generation;
    QString SettingsSummary;
    foundation::int32 ShaderCount = 0;
};

/// Frozen World, camera, graph and tooling inputs shown in Play on Device and sent to the shared jobs.
struct PlayOnDeviceSnapshot final
{
    QString ProjectRoot;
    QString RelativeWorld;
    QString StartingWorld;
    bool HasUnsavedAppliedEdits = false;
    bool HasUnappliedEdits = false;
    foundation::int32 UnappliedEditCount = 0;
    bool IsSceneBusy = false;
    bool HasCamera = false;
    bool IsPerspectiveCamera = false;
    DeviceCamera Camera;
    DeviceDemoGraphState Graph;
    QString EditorExecutable;
    QString OutputDirectory;
    QString PythonPath;
    QString ToolingRoot;
    /// Optional mobile_deploy.py state directory override (empty uses `<tooling>/out/mobile-deploy`).
    QString DeployStateDirectory;
    /// Optional test override for mobile_deploy.py path (empty uses `<tooling>/scripts/python/mobile_deploy.py`).
    QString DeployScriptPath;

    [[nodiscard]] bool HasWorldDiffersFromStart() const noexcept;
    [[nodiscard]] bool HasGraphMismatch() const noexcept;
    [[nodiscard]] bool CanOfferBuildAndPreview() const noexcept;
    [[nodiscard]] QString DescribeRevision() const;
    [[nodiscard]] QString DescribeCamera() const;
    [[nodiscard]] bool CanStartDeploy(const PlayOnDeviceSettings& settings, QString& outProblem) const;
};

/// High-level stage of the Editor Play on Device job.
enum class PlayOnDeviceStage : foundation::uint8
{
    Idle,
    ListingDevices,
    PreparingPackage,
    Deploying,
    Reinstalling,
};

/// Terminal outcome of a Play on Device deploy or reinstall job.
enum class PlayOnDeviceStatus : foundation::uint8
{
    ReadyToUnplug,
    Failed,
    Blocked,
    ToolMissing,
    InstallUnknown,
    Cancelled,
};

/// Structured completion record of a Play on Device job.
struct PlayOnDeviceOutcome final
{
    PlayOnDeviceStatus Status = PlayOnDeviceStatus::Failed;
    QString Stage;
    QString Summary;
    QString Repair;
    QString DemoIdentity;
    QString GraphGeneration;
    QString GraphSettings;
    QString BuildIdentity;
    QString LaunchNonce;
    QString VerifiedAt;
    QString WorldPath;
    QString GraphManifest;
    QString Configuration;
    QString Revision;
    bool HasAppliedEdits = false;
    bool CanReinstallPrevious = false;
    QString Details;
};

/// Read developer-local Play on Device settings from QSettings.
[[nodiscard]] PlayOnDeviceSettings ReadPlayOnDeviceSettings(const QSettings& settings);
/// Write developer-local Play on Device settings into QSettings.
void WritePlayOnDeviceSettings(QSettings& inoutSettings, const PlayOnDeviceSettings& settings);
/// Default demo output directory for a project root (`<root>/out/play-on-device`).
[[nodiscard]] QString GetDefaultPlayOnDeviceOutputDirectory(const QString& projectRoot);
/// Locate a built `ludus_device_player.app` from standard checkout/bundle paths; empty when none exists.
[[nodiscard]] QString FindDefaultDevicePlayerApp(const QString& toolingRoot, const QString& editorExecutable);
/// Locate a built Android device player APK from standard checkout/bundle paths; empty when none exists.
[[nodiscard]] QString FindDefaultAndroidPlayer(const QString& toolingRoot, const QString& editorExecutable);
/// True when the device, its player and, on an iPad, the profile are configured so one-action repeat can start
/// immediately.
[[nodiscard]] bool HasCompletePlayOnDeviceSetup(const PlayOnDeviceSettings& settings);

/// Parse the JSON stream emitted by `mobile_deploy.py --json devices`.
/// @param outMessage Why no device is listed, or which platform's devices could not be listed and how to fix that.
[[nodiscard]] bool
ParseMobileDeployDevicesOutput(const QByteArray& output, QList<PlayOnDeviceDevice>& outDevices, QString& outMessage);
/// Parse one JSON event line emitted by `mobile_deploy.py --json`.
[[nodiscard]] bool ParseMobileDeployEventLine(const QByteArray& line, PlayOnDeviceEvent& outEvent);
/// Parse the JSON result emitted by `python -m ludus_tools --json device prepare`.
[[nodiscard]] bool
ParseDevicePrepareOutput(const QByteArray& output, PlayOnDevicePreparedResult& outPrepared, QString& outError);
/// Build the arguments of `python -m ludus_tools --json device prepare` from snapshot and frozen World.
[[nodiscard]] bool BuildDevicePackagePrepareArguments(const PlayOnDeviceSnapshot& snapshot,
                                                      PlayOnDevicePlatform platform,
                                                      const WorldDocument& appliedWorld,
                                                      const QString& requestDirectory,
                                                      QStringList& outArguments,
                                                      QString& outError);
/// Build the arguments of `python <mobile_deploy.py> --json deploy ...`.
[[nodiscard]] QStringList BuildMobileDeployDeployArguments(const QString& scriptPath,
                                                           const PlayOnDeviceSnapshot& snapshot,
                                                           const PlayOnDeviceSettings& settings);
/// Build the arguments of `python <mobile_deploy.py> --json reinstall ...`.
[[nodiscard]] QStringList BuildMobileDeployReinstallArguments(const QString& scriptPath,
                                                              const PlayOnDeviceSnapshot& snapshot,
                                                              const PlayOnDeviceSettings& settings);
/// Map a mobile_deploy.py exit code and final event to a terminal status.
[[nodiscard]] PlayOnDeviceStatus ClassifyMobileDeployExitStatus(int exitCode, const PlayOnDeviceEvent& lastEvent);

/// Runs Play on Device listing, preparation, deployment and reinstall off the GUI thread.
/// Cancellation sends SIGTERM so staging is cleaned up and uncertain installs are reported honestly.
class PlayOnDeviceJob final : public QObject
{
    Q_OBJECT
public:
    explicit PlayOnDeviceJob(QObject* parentOrNull = nullptr);
    ~PlayOnDeviceJob() override;

    [[nodiscard]] bool StartListDevices(const QString& pythonPath,
                                        const QString& toolingRoot,
                                        const QString& deployScriptOverride = {},
                                        const QString& stateDirectoryOverride = {});
    [[nodiscard]] bool StartDeploy(const PlayOnDeviceSnapshot& snapshot,
                                   const WorldDocument& appliedWorld,
                                   const PlayOnDeviceSettings& settings);
    [[nodiscard]] bool StartReinstall(const PlayOnDeviceSnapshot& snapshot, const PlayOnDeviceSettings& settings);
    void Cancel();
    [[nodiscard]] bool WaitForFinished(foundation::int32 milliseconds);

    [[nodiscard]] LUDUS_INLINE bool IsActive() const noexcept
    {
        return mStage != PlayOnDeviceStage::Idle;
    }
    [[nodiscard]] LUDUS_INLINE PlayOnDeviceStage GetStage() const noexcept
    {
        return mStage;
    }

Q_SIGNALS:
    void DevicesListed(bool isSuccessful, const QList<PlayOnDeviceDevice>& devices, const QString& message);
    void StageChanged(PlayOnDeviceStage stage, const QString& title, const QString& detail);
    void Finished(const PlayOnDeviceOutcome& outcome);

private:
    void startProcess(const QString& pythonPath, const QString& toolingRoot, const QStringList& arguments);
    void startDeployStep();
    void handleStandardOutput();
    void handleProcessFinished(int exitCode, bool isCrashed);
    void finishDevices(int exitCode, bool isCrashed);
    void finishPrepare(int exitCode, bool isCrashed);
    void finishDeployOrReinstall(int exitCode, bool isCrashed, bool isReinstall);
    void cleanupRequestDirectory();
    void emitFailure(PlayOnDeviceStatus status,
                     const QString& stage,
                     const QString& summary,
                     const QString& repair,
                     bool canReinstallPrevious);
    [[nodiscard]] QString resolveDeployScript() const;
    [[nodiscard]] QString resolvePythonPath() const;
    [[nodiscard]] QString resolveToolingRoot() const;

    PlayOnDeviceStage mStage = PlayOnDeviceStage::Idle;
    PlayOnDeviceSnapshot mSnapshot;
    PlayOnDeviceSettings mSettings;
    PlayOnDevicePreparedResult mPrepared;
    PlayOnDeviceEvent mLastDeployEvent;
    QString mActiveDeployStage;
    QString mListPythonPath;
    QString mListToolingRoot;
    QString mListScriptOverride;
    QString mListStateDirectory;
    QString mRequestDirectory;
    QByteArray mStandardOutput;
    QByteArray mLineBuffer;
    QByteArray mStandardError;
    QStringList mLogLines;
    bool mIsCancelled = false;
    bool mHasInstallStarted = false;
    bool mDidForceKill = false;
    bool mHasPreviousPackage = false;
    QProcess* mProcessOrNull = nullptr;
    QTimer* mKillTimerOrNull = nullptr;
};
} // namespace ludus::editor
