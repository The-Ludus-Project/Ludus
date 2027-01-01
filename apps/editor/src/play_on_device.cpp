#include "internal/play_on_device.h"

#include "internal/world_document.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSettings>
#include <QTemporaryDir>
#if !defined(Q_OS_WASM)
#    include <QProcess>
#    include <QProcessEnvironment>
#    include <QTimer>
#endif

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
using foundation::int32;

constexpr int32 SHORT_DIGEST_CHARACTERS = 12;
constexpr int32 SETTING_FLOAT_PRECISION = 6;
#if !defined(Q_OS_WASM)
// Exceeds mobile_deploy.py's TERMINATE_GRACE_SECONDS (5 s) so the orchestrator can stop its child and report
// whether the device install became uncertain before a forced kill is used as a last resort.
constexpr int32 CANCEL_KILL_GRACE_MILLISECONDS = 10000;
constexpr int32 CANCEL_INSTALL_KILL_GRACE_MILLISECONDS = 15000;
constexpr int32 DESTRUCTOR_WAIT_MILLISECONDS = 1000;
constexpr int32 MAX_ERROR_TAIL_BYTES = 2048;
constexpr int32 MAX_LOG_LINES = 64;

bool IsDeviceMutationStage(const QString& stage)
{
    return stage == QStringLiteral("install") || stage == QStringLiteral("launch") ||
           stage == QStringLiteral("process") || stage == QStringLiteral("first-frame");
}
#endif

constexpr const char* SETTING_DEVICE_HANDLE = "deviceHandle";
constexpr const char* SETTING_PROFILE_PATH = "profilePath";
constexpr const char* SETTING_PLAYER_APP_PATH = "playerAppPath";
constexpr const char* SETTING_ANDROID_PLAYER_PATH = "androidPlayerPath";
constexpr const char* SETTING_BUNDLE_ID = "bundleId";
constexpr const char* SETTING_OUTPUT_DIRECTORY = "outputDirectory";
constexpr const char* SETTING_LAST_IDENTITY = "lastDemoIdentity";
constexpr const char* SETTING_LAST_WORLD = "lastDemoWorld";
constexpr const char* SETTING_LAST_GRAPH = "lastDemoGraph";
constexpr const char* SETTING_LAST_CONFIGURATION = "lastDemoConfiguration";
constexpr const char* SETTING_LAST_REVISION = "lastDemoRevision";
constexpr const char* SETTING_LAST_VERIFIED_AT = "lastVerifiedAt";

/// mobile_deploy_android.py, HANDLE_FAMILY.
constexpr const char* ANDROID_HANDLE_PREFIX = "android-";
constexpr const char* IOS_TARGET = "ipados-metal";
constexpr const char* ANDROID_TARGET = "android-vulkan";

QString ShortDigest(const QString& digest)
{
    return digest.size() > SHORT_DIGEST_CHARACTERS ? digest.left(SHORT_DIGEST_CHARACTERS) : digest;
}

QString FormatSettingsObject(const QJsonObject& settingsObject)
{
    QStringList parts;
    for (QJsonObject::const_iterator iterator = settingsObject.constBegin(); iterator != settingsObject.constEnd();
         ++iterator)
    {
        const QJsonValue value = iterator.value();
        QString formatted;
        if (value.isBool() == true)
        {
            formatted = value.toBool() == true ? QStringLiteral("true") : QStringLiteral("false");
        }
        else if (value.isDouble() == true)
        {
            formatted = QString::number(value.toDouble(), 'g', SETTING_FLOAT_PRECISION);
        }
        else if (value.isString() == true)
        {
            formatted = value.toString();
        }
        else
        {
            formatted = QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
        }
        parts.append(QStringLiteral("%1=%2").arg(iterator.key(), formatted));
    }
    return parts.join(QStringLiteral(", "));
}

bool ParseJsonObject(const QByteArray& bytes, QJsonObject& outObject, QString& outError)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || document.isObject() == false)
    {
        outError = parseError.error != QJsonParseError::NoError ? parseError.errorString()
                                                                : QStringLiteral("Expected a JSON object.");
        return false;
    }
    outObject = document.object();
    return true;
}

void AppendOutputPointer(QStringList& inoutArguments, const PlayOnDeviceSnapshot& snapshot)
{
    if (snapshot.DeployStateDirectory.isEmpty() == false)
    {
        inoutArguments << QStringLiteral("--state-dir") << snapshot.DeployStateDirectory;
    }
}

#if !defined(Q_OS_WASM)
QString DescribeStageTitle(const QString& stage)
{
    if (stage == QStringLiteral("tools"))
    {
        return QStringLiteral("Checking host tools");
    }
    if (stage == QStringLiteral("select"))
    {
        return QStringLiteral("Checking selected device");
    }
    if (stage == QStringLiteral("demo"))
    {
        return QStringLiteral("Staging verified demo package");
    }
    if (stage == QStringLiteral("sign"))
    {
        return QStringLiteral("Signing development app");
    }
    if (stage == QStringLiteral("install"))
    {
        return QStringLiteral("Installing on device");
    }
    if (stage == QStringLiteral("launch"))
    {
        return QStringLiteral("Launching device player");
    }
    if (stage == QStringLiteral("process"))
    {
        return QStringLiteral("Confirming player launch");
    }
    if (stage == QStringLiteral("first-frame"))
    {
        return QStringLiteral("Confirming first presented frame");
    }
    return stage.isEmpty() == false ? stage : QStringLiteral("Running device job");
}

bool HasPreviousDemoPointer(const QString& outputDirectory)
{
    if (outputDirectory.isEmpty() == true)
    {
        return false;
    }
    return QFileInfo::exists(QDir(outputDirectory).filePath(QStringLiteral("current.json"))) == true;
}

QString ExtractTail(const QByteArray& bytes)
{
    const QByteArray tail = bytes.size() > MAX_ERROR_TAIL_BYTES ? bytes.right(MAX_ERROR_TAIL_BYTES) : bytes;
    return QString::fromUtf8(tail).trimmed();
}
#endif
} // namespace

PlayOnDevicePlatform GetPlayOnDevicePlatform(const QString& deviceHandle)
{
    return deviceHandle.trimmed().startsWith(QLatin1StringView(ANDROID_HANDLE_PREFIX)) == true
               ? PlayOnDevicePlatform::Android
               : PlayOnDevicePlatform::Ios;
}

PlayOnDevicePlatform PlayOnDeviceSettings::GetPlatform() const
{
    return GetPlayOnDevicePlatform(DeviceHandle);
}

QString PlayOnDeviceSettings::GetPlayerPath() const
{
    return (GetPlatform() == PlayOnDevicePlatform::Android ? AndroidPlayerPath : PlayerAppPath).trimmed();
}

QString PlayOnDeviceDevice::DescribeDisplay() const
{
    QString label = Handle;
    if (MarketingName.isEmpty() == false)
    {
        label += QStringLiteral(" — %1").arg(MarketingName);
    }
    if (OsVersion.isEmpty() == false)
    {
        label += QStringLiteral(" (%1 %2)").arg(Platform, OsVersion);
    }
    if (IsReady == true)
    {
        label += QStringLiteral(" · Ready");
    }
    else if (Problems.isEmpty() == false)
    {
        label += QStringLiteral(" · Not ready: %1").arg(Problems.join(QStringLiteral("; ")));
    }
    else
    {
        label += QStringLiteral(" · Not ready");
    }
    return label;
}

bool PlayOnDeviceSnapshot::HasWorldDiffersFromStart() const noexcept
{
    return RelativeWorld.isEmpty() == false && StartingWorld.isEmpty() == false && RelativeWorld != StartingWorld;
}

bool PlayOnDeviceSnapshot::HasGraphMismatch() const noexcept
{
    if (Graph.IsLoaded == false || Graph.IsBuiltIn == true)
    {
        return false;
    }
    return Graph.IsDirty == true || Graph.IsJobActive == true || Graph.IsBuildPending == true ||
           Graph.BuildProblem.isEmpty() == false || Graph.IsPreviewPresented == false ||
           Graph.IsPreviewCurrent == false || Graph.IsPreviewFallback == true;
}

bool PlayOnDeviceSnapshot::CanOfferBuildAndPreview() const noexcept
{
    if (Graph.IsLoaded == false || Graph.IsBuiltIn == true || Graph.IsJobActive == true)
    {
        return false;
    }
    return Graph.BuildProblem.isEmpty() == false || Graph.IsPreviewPresented == false ||
           Graph.IsPreviewCurrent == false || Graph.IsPreviewFallback == true;
}

QString PlayOnDeviceSnapshot::DescribeRevision() const
{
    QStringList parts;
    if (Graph.PresentedGeneration != 0)
    {
        parts.append(QStringLiteral("gen %1").arg(Graph.PresentedGeneration));
    }
    if (Graph.PresentedSourceRevision != 0)
    {
        parts.append(QStringLiteral("source rev %1").arg(Graph.PresentedSourceRevision));
    }
    if (Graph.PresentedInputIdentity.isEmpty() == false)
    {
        parts.append(ShortDigest(QString::fromLatin1(Graph.PresentedInputIdentity.toHex())));
    }
    if (HasUnsavedAppliedEdits == true)
    {
        parts.append(QStringLiteral("unsaved applied edits"));
    }
    return parts.isEmpty() == false ? parts.join(QStringLiteral(" · ")) : QStringLiteral("Unverified");
}

QString PlayOnDeviceSnapshot::DescribeCamera() const
{
    if (HasCamera == false)
    {
        return QStringLiteral("No viewport camera");
    }
    if (IsPerspectiveCamera == false)
    {
        return QStringLiteral("Orthographic (switch to Perspective)");
    }
    const double fovDegrees = foundation::math::RadiansToDegrees(static_cast<double>(Camera.View.VerticalFov));
    return QStringLiteral("Eye (%1, %2, %3) → Target (%4, %5, %6) · FOV %7° · %8×%9 (fit)")
        .arg(Camera.View.EyeWorld.X, 0, 'f', 2)
        .arg(Camera.View.EyeWorld.Y, 0, 'f', 2)
        .arg(Camera.View.EyeWorld.Z, 0, 'f', 2)
        .arg(Camera.View.TargetWorld.X, 0, 'f', 2)
        .arg(Camera.View.TargetWorld.Y, 0, 'f', 2)
        .arg(Camera.View.TargetWorld.Z, 0, 'f', 2)
        .arg(fovDegrees, 0, 'f', 1)
        .arg(Camera.Width)
        .arg(Camera.Height);
}

bool PlayOnDeviceSnapshot::CanStartDeploy(const PlayOnDeviceSettings& settings, QString& outProblem) const
{
    outProblem.clear();
    if (ProjectRoot.isEmpty() == true)
    {
        outProblem = QStringLiteral("Open a Ludus project before using Play on Device.");
        return false;
    }
    if (RelativeWorld.isEmpty() == true)
    {
        outProblem = QStringLiteral("Open a saved World inside the project before using Play on Device.");
        return false;
    }
    if (HasUnappliedEdits == true)
    {
        outProblem = UnappliedEditCount == 1
                         ? QStringLiteral("Apply or reset 1 unapplied World edit before deploying to the device.")
                         : QStringLiteral("Apply or reset %1 unapplied World edits before deploying to the device.")
                               .arg(UnappliedEditCount);
        return false;
    }
    if (IsSceneBusy == true)
    {
        outProblem = QStringLiteral("Wait for the World scene to finish preparing, then deploy.");
        return false;
    }
    if (HasCamera == false || IsPerspectiveCamera == false || Camera.Width == 0 || Camera.Height == 0)
    {
        outProblem = QStringLiteral("Switch the World viewport to a Perspective camera with a visible drawable "
                                    "before deploying.");
        return false;
    }
    if (Graph.IsLoaded == false)
    {
        outProblem = QStringLiteral("Open a project-owned raster render graph before using Play on Device.");
        return false;
    }
    if (Graph.IsBuiltIn == true)
    {
        outProblem = QStringLiteral("Play on Device requires a project-owned raster render graph instead of Engine "
                                    "Raster. Create or open a project graph and choose Build & Preview.");
        return false;
    }
    if (Graph.GraphManifestPath.isEmpty() == true)
    {
        outProblem = QStringLiteral("Create a .lushader.json build manifest for the active render graph before "
                                    "deploying.");
        return false;
    }
    if (Graph.Configuration.isEmpty() == true)
    {
        outProblem = QStringLiteral("Select a graph configuration before deploying.");
        return false;
    }
    if (Graph.IsJobActive == true || Graph.IsBuildPending == true)
    {
        outProblem = QStringLiteral("A render-graph build is running. Wait for it to finish and present, or cancel "
                                    "it, before deploying.");
        return false;
    }
    if (Graph.BuildProblem.isEmpty() == false)
    {
        outProblem = QStringLiteral("The latest render-graph build failed while the viewport kept an earlier image. "
                                    "Fix the error, choose Build & Preview, and wait for a matching frame: %1")
                         .arg(Graph.BuildProblem);
        return false;
    }
    if (Graph.IsDirty == true)
    {
        outProblem = QStringLiteral("Save the render graph, choose Build & Preview, and wait for the viewport to "
                                    "show the new frame before deploying.");
        return false;
    }
    if (Graph.IsPreviewFallback == true)
    {
        outProblem = QStringLiteral("The viewport fell back from the selected graph. Resolve the failure and choose "
                                    "Build & Preview before deploying.");
        return false;
    }
    if (Graph.IsPreviewPresented == false || Graph.IsPreviewCurrent == false)
    {
        outProblem = QStringLiteral("The viewport does not yet show the current build of the active graph. Choose "
                                    "Build & Preview and wait for a matching frame before deploying.");
        return false;
    }
    if (settings.DeviceHandle.trimmed().isEmpty() == true)
    {
        outProblem = QStringLiteral("Select a connected iPad or Android device from the device list. Play on Device "
                                    "never picks a device automatically.");
        return false;
    }
    const bool isAndroid = settings.GetPlatform() == PlayOnDevicePlatform::Android;
    if (isAndroid == true && QFileInfo(settings.GetPlayerPath()).isFile() == false)
    {
        outProblem =
            QStringLiteral("Select the built Android player, ludus-device-player-debug.apk. Build it with the "
                           "android-device-player-development preset and Gradle in apps/device_player/android.");
        return false;
    }
    if (isAndroid == false &&
        (settings.GetPlayerPath().isEmpty() == true || QFileInfo(settings.GetPlayerPath()).isDir() == false))
    {
        outProblem = QStringLiteral("Select the built ludus_device_player.app bundle (build preset "
                                    "ios-device-player-development).");
        return false;
    }
    if (isAndroid == false &&
        (settings.ProfilePath.trimmed().isEmpty() == true || QFileInfo(settings.ProfilePath).isFile() == false))
    {
        outProblem = QStringLiteral("Select a valid local iOS development .mobileprovision profile downloaded in "
                                    "Xcode.");
        return false;
    }
    if (QFileInfo(EditorExecutable).isAbsolute() == false)
    {
        outProblem = QStringLiteral("An absolute Ludus Editor executable path is required to capture the World.");
        return false;
    }
    return true;
}

PlayOnDeviceSettings ReadPlayOnDeviceSettings(const QSettings& settings)
{
    const QString prefix = QString::fromLatin1(PLAY_ON_DEVICE_SETTINGS_GROUP) + QLatin1Char('/');
    return
    {
        .DeviceHandle = settings.value(prefix + QString::fromLatin1(SETTING_DEVICE_HANDLE)).toString(),
        .ProfilePath = settings.value(prefix + QString::fromLatin1(SETTING_PROFILE_PATH)).toString(),
        .PlayerAppPath = settings.value(prefix + QString::fromLatin1(SETTING_PLAYER_APP_PATH)).toString(),
        .AndroidPlayerPath = settings.value(prefix + QString::fromLatin1(SETTING_ANDROID_PLAYER_PATH)).toString(),
        .BundleId = settings.value(prefix + QString::fromLatin1(SETTING_BUNDLE_ID)).toString(),
        .OutputDirectory = settings.value(prefix + QString::fromLatin1(SETTING_OUTPUT_DIRECTORY)).toString(),
        .LastDemoIdentity = settings.value(prefix + QString::fromLatin1(SETTING_LAST_IDENTITY)).toString(),
        .LastDemoWorld = settings.value(prefix + QString::fromLatin1(SETTING_LAST_WORLD)).toString(),
        .LastDemoGraph = settings.value(prefix + QString::fromLatin1(SETTING_LAST_GRAPH)).toString(),
        .LastDemoConfiguration = settings.value(prefix + QString::fromLatin1(SETTING_LAST_CONFIGURATION)).toString(),
        .LastDemoRevision = settings.value(prefix + QString::fromLatin1(SETTING_LAST_REVISION)).toString(),
        .LastVerifiedAt = settings.value(prefix + QString::fromLatin1(SETTING_LAST_VERIFIED_AT)).toString(),
    };
}

void WritePlayOnDeviceSettings(QSettings& inoutSettings, const PlayOnDeviceSettings& settings)
{
    const QString prefix = QString::fromLatin1(PLAY_ON_DEVICE_SETTINGS_GROUP) + QLatin1Char('/');
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_DEVICE_HANDLE), settings.DeviceHandle.trimmed());
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_PROFILE_PATH), settings.ProfilePath.trimmed());
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_PLAYER_APP_PATH), settings.PlayerAppPath.trimmed());
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_ANDROID_PLAYER_PATH),
                           settings.AndroidPlayerPath.trimmed());
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_BUNDLE_ID), settings.BundleId.trimmed());
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_OUTPUT_DIRECTORY), settings.OutputDirectory.trimmed());
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_LAST_IDENTITY), settings.LastDemoIdentity);
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_LAST_WORLD), settings.LastDemoWorld);
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_LAST_GRAPH), settings.LastDemoGraph);
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_LAST_CONFIGURATION), settings.LastDemoConfiguration);
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_LAST_REVISION), settings.LastDemoRevision);
    inoutSettings.setValue(prefix + QString::fromLatin1(SETTING_LAST_VERIFIED_AT), settings.LastVerifiedAt);
}

QString GetDefaultPlayOnDeviceOutputDirectory(const QString& projectRoot)
{
    if (projectRoot.isEmpty() == true)
    {
        return {};
    }
    return QDir(projectRoot).filePath(QString::fromLatin1(PLAY_ON_DEVICE_OUTPUT_RELATIVE_PATH));
}

QString FindDefaultDevicePlayerApp(const QString& toolingRoot, const QString& editorExecutable)
{
    QStringList candidates;
    if (toolingRoot.isEmpty() == false)
    {
        candidates.append(
            QDir(toolingRoot)
                .filePath(QStringLiteral(
                    "out/build/ios-device-player-development/apps/device_player/ludus_device_player.app")));
    }
    if (editorExecutable.isEmpty() == false)
    {
        const QDir editorDirectory = QFileInfo(editorExecutable).absoluteDir();
        candidates.append(editorDirectory.filePath(QStringLiteral("ludus_device_player.app")));
        candidates.append(editorDirectory.filePath(QStringLiteral("../device_player/ludus_device_player.app")));
    }
    for (const QString& candidate : candidates)
    {
        const QFileInfo info(candidate);
        if (info.isDir() == true)
        {
            return info.canonicalFilePath().isEmpty() == false ? info.canonicalFilePath() : info.absoluteFilePath();
        }
    }
    return {};
}

QString FindDefaultAndroidPlayer(const QString& toolingRoot, const QString& editorExecutable)
{
    const QString name = QStringLiteral("ludus-device-player-debug.apk");
    QStringList candidates;
    if (toolingRoot.isEmpty() == false)
    {
        candidates.append(
            QDir(toolingRoot).filePath(QStringLiteral("apps/device_player/android/build/outputs/apk/debug/") + name));
    }
    if (editorExecutable.isEmpty() == false)
    {
        candidates.append(QFileInfo(editorExecutable).absoluteDir().filePath(name));
    }
    for (const QString& candidate : candidates)
    {
        const QFileInfo info(candidate);
        if (info.isFile() == true)
        {
            return info.canonicalFilePath();
        }
    }
    return {};
}

bool HasCompletePlayOnDeviceSetup(const PlayOnDeviceSettings& settings)
{
    if (settings.GetPlatform() == PlayOnDevicePlatform::Android)
    {
        return QFileInfo(settings.GetPlayerPath()).isFile() == true;
    }
    return settings.DeviceHandle.trimmed().isEmpty() == false && settings.ProfilePath.trimmed().isEmpty() == false &&
           QFileInfo(settings.ProfilePath).isFile() == true && settings.PlayerAppPath.trimmed().isEmpty() == false &&
           QFileInfo(settings.PlayerAppPath).isDir() == true;
}

bool ParseMobileDeployDevicesOutput(const QByteArray& output,
                                    QList<PlayOnDeviceDevice>& outDevices,
                                    QString& outMessage)
{
    QList<PlayOnDeviceDevice> parsed;
    bool hasResult = false;
    const QList<QByteArray> lines = output.split('\n');
    for (const QByteArray& rawLine : lines)
    {
        const QByteArray trimmed = rawLine.trimmed();
        if (trimmed.isEmpty() == true)
        {
            continue;
        }
        QJsonObject object;
        QString parseError;
        if (ParseJsonObject(trimmed, object, parseError) == false)
        {
            continue;
        }
        if (object.value("event"_L1).toString() != QStringLiteral("result"))
        {
            continue;
        }
        hasResult = true;
        const QJsonArray devicesArray = object.value("devices"_L1).toArray();
        for (const QJsonValue entry : devicesArray)
        {
            const QJsonObject item = entry.toObject();
            const QString handle = item.value("handle"_L1).toString();
            if (handle.isEmpty() == true)
            {
                continue;
            }
            QStringList problems;
            for (const QJsonValue problem : item.value("problems"_L1).toArray())
            {
                problems.append(problem.toString());
            }
            parsed.append(
            {
                .Handle = handle,
                .Platform = item.value("platform"_L1).toString(QStringLiteral("iOS")),
                .MarketingName = item.value("marketingName"_L1).toString(),
                .Model = item.value("model"_L1).toString(),
                .OsVersion = item.value("osVersion"_L1).toString(),
                .IsReady = item.value("ready"_L1).toBool(false),
                .Problems = problems,
            });
        }
        const QString reason = object.value("reason"_L1).toString();
        const QString repair = object.value("repair"_L1).toString();
        if (parsed.isEmpty() == true && reason.isEmpty() == false)
        {
            outMessage = repair.isEmpty() == true ? reason : QStringLiteral("%1 %2").arg(reason, repair);
        }
        else if (parsed.isEmpty() == false)
        {
            QStringList missing;
            for (const QJsonValue entry : object.value("unavailable"_L1).toArray())
            {
                const QJsonObject item = entry.toObject();
                missing.append(QStringLiteral("%1 devices are not listed: %2 %3")
                                   .arg(item.value("platform"_L1).toString(),
                                        item.value("reason"_L1).toString(),
                                        item.value("repair"_L1).toString()));
            }
            outMessage = missing.join(QLatin1Char(' '));
        }
    }
    if (hasResult == false)
    {
        outMessage = QStringLiteral("Could not parse the device list returned by mobile-deploy.");
        return false;
    }
    outDevices = foundation::Move(parsed);
    return true;
}

bool ParseMobileDeployEventLine(const QByteArray& line, PlayOnDeviceEvent& outEvent)
{
    QJsonObject object;
    QString parseError;
    if (ParseJsonObject(line.trimmed(), object, parseError) == false)
    {
        return false;
    }
    const QString eventType = object.value("event"_L1).toString();
    if (eventType != QStringLiteral("stage") && eventType != QStringLiteral("result"))
    {
        return false;
    }
    const QJsonObject demoObject = object.value("demo"_L1).toObject();
    const QJsonObject changesObject = object.value("deviceChanges"_L1).toObject();
    outEvent =
    {
        .IsStage = eventType == QStringLiteral("stage"),
        .IsResult = eventType == QStringLiteral("result"),
        .Stage = object.value("stage"_L1).toString(),
        .Status = object.value("status"_L1).toString(),
        .Message = object.value("message"_L1).toString(),
        .Reason = object.value("reason"_L1).toString(),
        .Repair = object.value("repair"_L1).toString(),
        .Build = object.value("build"_L1).toString(),
        .Launch = object.value("launch"_L1).toString(),
        .DemoPackage = demoObject.value("package"_L1).toString(),
        .DemoGraph = demoObject.value("graph"_L1).toString(),
        .Retained = object.value("retained"_L1).toString(),
        .InstallChange = changesObject.value("install"_L1).toString(),
        .LaunchChange = changesObject.value("launch"_L1).toString(),
        .Seconds = object.value("seconds"_L1).toDouble(0.0),
    };
    return true;
}

bool ParseDevicePrepareOutput(const QByteArray& output, PlayOnDevicePreparedResult& outPrepared, QString& outError)
{
    QJsonObject object;
    if (ParseJsonObject(output.trimmed(), object, outError) == false)
    {
        return false;
    }
    if (object.contains("error"_L1) == true)
    {
        const QJsonObject errorObject = object.value("error"_L1).toObject();
        outError = errorObject.value("message"_L1).toString();
        if (outError.isEmpty() == true)
        {
            outError = QStringLiteral("Device demo preparation failed.");
        }
        return false;
    }
    const QJsonObject packageObject = object.value("device_package"_L1).toObject();
    if (packageObject.isEmpty() == true || packageObject.value("identity"_L1).toString().isEmpty() == true)
    {
        outError = QStringLiteral("Device demo preparation returned no package identity.");
        return false;
    }
    const QJsonObject worldObject = packageObject.value("world"_L1).toObject();
    const QJsonObject graphObject = packageObject.value("graph"_L1).toObject();
    outPrepared =
    {
        .Identity = packageObject.value("identity"_L1).toString(),
        .PackagePath = packageObject.value("package"_L1).toString(),
        .PreviousIdentity = packageObject.value("previous"_L1).toString(),
        .Target = packageObject.value("target"_L1).toString(),
        .WorldPath = worldObject.value("path"_L1).toString(),
        .HasAppliedEdits = worldObject.value("applied_edits"_L1).toBool(false),
        .GraphManifest = graphObject.value("manifest"_L1).toString(),
        .Configuration = graphObject.value("configuration"_L1).toString(),
        .Generation = graphObject.value("generation"_L1).toString(),
        .SettingsSummary = FormatSettingsObject(graphObject.value("settings"_L1).toObject()),
        .ShaderCount = static_cast<int32>(packageObject.value("shaders"_L1).toInt(0)),
    };
    return true;
}

bool BuildDevicePackagePrepareArguments(const PlayOnDeviceSnapshot& snapshot,
                                        PlayOnDevicePlatform platform,
                                        const WorldDocument& appliedWorld,
                                        const QString& requestDirectory,
                                        QStringList& outArguments,
                                        QString& outError)
{
    const QString outputDirectory = snapshot.OutputDirectory.isEmpty() == false
                                        ? snapshot.OutputDirectory
                                        : GetDefaultPlayOnDeviceOutputDirectory(snapshot.ProjectRoot);
    const DevicePackageRequest request
    {
        .ProjectRoot = snapshot.ProjectRoot,
        .RelativeWorld = snapshot.RelativeWorld,
        .Camera = snapshot.Camera,
        .GraphManifest = snapshot.Graph.GraphManifestPath,
        .Configuration = snapshot.Graph.Configuration,
        .PresentedGeneration = snapshot.Graph.PresentedBuildTreePath,
        .OutputDirectory = outputDirectory,
        .EditorExecutable = snapshot.EditorExecutable,
        .Target = QString::fromLatin1(platform == PlayOnDevicePlatform::Android ? ANDROID_TARGET : IOS_TARGET),
    };
    QStringList arguments;
    if (WriteDevicePackageRequest(request, appliedWorld, requestDirectory, arguments, outError) == false)
    {
        return false;
    }
    if (snapshot.ToolingRoot.isEmpty() == false)
    {
        arguments << QStringLiteral("--tooling-root") << snapshot.ToolingRoot;
    }
    const RenderGraphBuildSettings& buildSettings = snapshot.Graph.BuildSettings;
    if (buildSettings.ShouldOverrideTools == true)
    {
        if (buildSettings.Tools.Helper.isEmpty() == false)
        {
            arguments << QStringLiteral("--helper") << buildSettings.Tools.Helper;
        }
        if (buildSettings.Tools.Compiler.isEmpty() == false)
        {
            arguments << QStringLiteral("--compiler") << buildSettings.Tools.Compiler;
        }
        if (buildSettings.Tools.Validator.isEmpty() == false)
        {
            arguments << QStringLiteral("--validator") << buildSettings.Tools.Validator;
        }
        if (buildSettings.Tools.SpirvCross.isEmpty() == false)
        {
            arguments << QStringLiteral("--spirv-cross") << buildSettings.Tools.SpirvCross;
        }
    }
    if (buildSettings.WorkerSocket.isEmpty() == false)
    {
        arguments << QStringLiteral("--worker-socket") << buildSettings.WorkerSocket;
    }
    outArguments = arguments;
    return true;
}

QStringList BuildMobileDeployDeployArguments(const QString& scriptPath,
                                             const PlayOnDeviceSnapshot& snapshot,
                                             const PlayOnDeviceSettings& settings)
{
    const QString outputDirectory = settings.OutputDirectory.isEmpty() == false
                                        ? settings.OutputDirectory
                                        : (snapshot.OutputDirectory.isEmpty() == false
                                               ? snapshot.OutputDirectory
                                               : GetDefaultPlayOnDeviceOutputDirectory(snapshot.ProjectRoot));
    QStringList arguments{scriptPath, QStringLiteral("--json")};
    AppendOutputPointer(arguments, snapshot);
    arguments << QStringLiteral("deploy") << settings.GetPlayerPath() << QStringLiteral("--demo") << outputDirectory
              << QStringLiteral("--device") << settings.DeviceHandle.trimmed();
    if (settings.GetPlatform() == PlayOnDevicePlatform::Android)
    {
        // The APK names its own application ID, and this user's Android debug key signs the demo.
        return arguments;
    }
    arguments << QStringLiteral("--profile") << settings.ProfilePath.trimmed();
    if (settings.BundleId.trimmed().isEmpty() == false)
    {
        arguments << QStringLiteral("--bundle-id") << settings.BundleId.trimmed();
    }
    return arguments;
}

QStringList BuildMobileDeployReinstallArguments(const QString& scriptPath,
                                                const PlayOnDeviceSnapshot& snapshot,
                                                const PlayOnDeviceSettings& settings)
{
    QStringList arguments{scriptPath, QStringLiteral("--json")};
    AppendOutputPointer(arguments, snapshot);
    arguments << QStringLiteral("reinstall") << QStringLiteral("--device") << settings.DeviceHandle.trimmed();
    if (settings.GetPlatform() == PlayOnDevicePlatform::Android)
    {
        return arguments;
    }
    if (settings.ProfilePath.trimmed().isEmpty() == false)
    {
        arguments << QStringLiteral("--profile") << settings.ProfilePath.trimmed();
    }
    if (settings.BundleId.trimmed().isEmpty() == false)
    {
        arguments << QStringLiteral("--bundle-id") << settings.BundleId.trimmed();
    }
    return arguments;
}

PlayOnDeviceStatus ClassifyMobileDeployExitStatus(int exitCode, const PlayOnDeviceEvent& lastEvent)
{
    if (exitCode == 0 && lastEvent.Status == QStringLiteral("passed"))
    {
        return PlayOnDeviceStatus::ReadyToUnplug;
    }
    if (exitCode == PLAY_ON_DEVICE_EXIT_UNKNOWN || lastEvent.Status == QStringLiteral("unknown"))
    {
        return PlayOnDeviceStatus::InstallUnknown;
    }
    if (exitCode == PLAY_ON_DEVICE_EXIT_CANCELLED || lastEvent.Status == QStringLiteral("cancelled"))
    {
        return PlayOnDeviceStatus::Cancelled;
    }
    if (exitCode == PLAY_ON_DEVICE_EXIT_TOOL_MISSING || lastEvent.Status == QStringLiteral("not-installed"))
    {
        return PlayOnDeviceStatus::ToolMissing;
    }
    if (exitCode == PLAY_ON_DEVICE_EXIT_BLOCKED || lastEvent.Status == QStringLiteral("blocked"))
    {
        return PlayOnDeviceStatus::Blocked;
    }
    return PlayOnDeviceStatus::Failed;
}

PlayOnDeviceJob::PlayOnDeviceJob(QObject* parentOrNull) : QObject(parentOrNull) {}

PlayOnDeviceJob::~PlayOnDeviceJob()
{
#if !defined(Q_OS_WASM)
    if (mKillTimerOrNull != nullptr)
    {
        mKillTimerOrNull->stop();
    }
    if (mProcessOrNull != nullptr)
    {
        mProcessOrNull->disconnect(this);
        mProcessOrNull->terminate();
        if (mProcessOrNull->waitForFinished(DESTRUCTOR_WAIT_MILLISECONDS) == false)
        {
            mProcessOrNull->kill();
            static_cast<void>(mProcessOrNull->waitForFinished(DESTRUCTOR_WAIT_MILLISECONDS));
        }
    }
#endif
    cleanupRequestDirectory();
}

QString PlayOnDeviceJob::resolveDeployScript() const
{
    if (mStage == PlayOnDeviceStage::ListingDevices && mListScriptOverride.isEmpty() == false)
    {
        return mListScriptOverride;
    }
    if (mSnapshot.DeployScriptPath.isEmpty() == false)
    {
        return mSnapshot.DeployScriptPath;
    }
    return QDir(resolveToolingRoot()).filePath(QStringLiteral("scripts/python/mobile_deploy.py"));
}

QString PlayOnDeviceJob::resolvePythonPath() const
{
    const QString configured = mStage == PlayOnDeviceStage::ListingDevices ? mListPythonPath : mSnapshot.PythonPath;
    return configured.isEmpty() == false ? configured : QStringLiteral("python3");
}

QString PlayOnDeviceJob::resolveToolingRoot() const
{
    return mStage == PlayOnDeviceStage::ListingDevices ? mListToolingRoot : mSnapshot.ToolingRoot;
}

void PlayOnDeviceJob::cleanupRequestDirectory()
{
    if (mRequestDirectory.isEmpty() == false)
    {
        QDir(mRequestDirectory).removeRecursively();
        mRequestDirectory.clear();
    }
}

bool PlayOnDeviceJob::StartListDevices(const QString& pythonPath,
                                       const QString& toolingRoot,
                                       const QString& deployScriptOverride,
                                       const QString& stateDirectoryOverride)
{
    if (IsActive() == true)
    {
        return false;
    }
#if defined(Q_OS_WASM)
    Q_UNUSED(pythonPath);
    Q_UNUSED(toolingRoot);
    Q_UNUSED(deployScriptOverride);
    Q_UNUSED(stateDirectoryOverride);
    Q_EMIT DevicesListed(false, {}, QStringLiteral("Play on Device is not available in the browser editor."));
    return false;
#else
    mListPythonPath = pythonPath;
    mListToolingRoot = toolingRoot;
    mListScriptOverride = deployScriptOverride;
    mListStateDirectory = stateDirectoryOverride;
    mSnapshot = {};
    mSnapshot.DeployStateDirectory = stateDirectoryOverride;
    mStage = PlayOnDeviceStage::ListingDevices;
    mIsCancelled = false;
    mStandardOutput.clear();
    mLineBuffer.clear();
    mStandardError.clear();
    const QString script = resolveDeployScript();
    if (QFileInfo(script).isFile() == false)
    {
        mStage = PlayOnDeviceStage::Idle;
        Q_EMIT DevicesListed(false, {}, QStringLiteral("mobile_deploy.py was not found at %1.").arg(script));
        return false;
    }
    QStringList arguments{script, QStringLiteral("--json")};
    if (stateDirectoryOverride.isEmpty() == false)
    {
        arguments << QStringLiteral("--state-dir") << stateDirectoryOverride;
    }
    arguments << QStringLiteral("devices");
    Q_EMIT StageChanged(mStage,
                        QStringLiteral("Refreshing devices"),
                        QStringLiteral("Looking for connected iPads and Android devices…"));
    startProcess(resolvePythonPath(), toolingRoot, arguments);
    return true;
#endif
}

bool PlayOnDeviceJob::StartDeploy(const PlayOnDeviceSnapshot& snapshot,
                                  const WorldDocument& appliedWorld,
                                  const PlayOnDeviceSettings& settings)
{
    if (IsActive() == true)
    {
        return false;
    }
#if defined(Q_OS_WASM)
    Q_UNUSED(snapshot);
    Q_UNUSED(appliedWorld);
    Q_UNUSED(settings);
    emitFailure(PlayOnDeviceStatus::Failed,
                QStringLiteral("prepare"),
                QStringLiteral("Play on Device is not available in the browser editor."),
                QStringLiteral("Open this project in the desktop Editor."),
                false);
    return false;
#else
    QString problem;
    if (snapshot.CanStartDeploy(settings, problem) == false)
    {
        emitFailure(PlayOnDeviceStatus::Blocked, QStringLiteral("check"), problem, {}, false);
        return false;
    }
    mSnapshot = snapshot;
    mSettings = settings;
    mSnapshot.OutputDirectory = settings.OutputDirectory.isEmpty() == false
                                    ? settings.OutputDirectory
                                    : (snapshot.OutputDirectory.isEmpty() == false
                                           ? snapshot.OutputDirectory
                                           : GetDefaultPlayOnDeviceOutputDirectory(snapshot.ProjectRoot));
    mPrepared = {};
    mLastDeployEvent = {};
    mLogLines.clear();
    mStandardOutput.clear();
    mLineBuffer.clear();
    mStandardError.clear();
    mIsCancelled = false;
    mHasPreviousPackage = HasPreviousDemoPointer(mSnapshot.OutputDirectory);

    const QString deployScript =
        QFileInfo(resolveDeployScript()).isFile() == true
            ? resolveDeployScript()
            : QDir(snapshot.ToolingRoot).filePath(QStringLiteral("scripts/python/mobile_deploy.py"));
    if (QFileInfo(deployScript).isFile() == false)
    {
        emitFailure(PlayOnDeviceStatus::ToolMissing,
                    QStringLiteral("tools"),
                    QStringLiteral("mobile_deploy.py was not found at %1.").arg(deployScript),
                    QStringLiteral("Check the Editor tooling root and try again."),
                    mHasPreviousPackage);
        return false;
    }

    QDir().mkpath(mSnapshot.OutputDirectory);
    QTemporaryDir requestDir(QDir(mSnapshot.OutputDirectory).filePath(QStringLiteral(".request-XXXXXX")));
    requestDir.setAutoRemove(false);
    if (requestDir.isValid() == false)
    {
        emitFailure(PlayOnDeviceStatus::Failed,
                    QStringLiteral("prepare"),
                    QStringLiteral("Could not create a staging directory under %1.").arg(mSnapshot.OutputDirectory),
                    QStringLiteral("Choose a writable output folder and retry."),
                    mHasPreviousPackage);
        return false;
    }
    mRequestDirectory = requestDir.path();
    QStringList prepareArguments;
    QString error;
    if (BuildDevicePackagePrepareArguments(mSnapshot,
                                           settings.GetPlatform(),
                                           appliedWorld,
                                           mRequestDirectory,
                                           prepareArguments,
                                           error) == false)
    {
        cleanupRequestDirectory();
        emitFailure(PlayOnDeviceStatus::Failed,
                    QStringLiteral("prepare"),
                    error,
                    QStringLiteral("Repair the World or graph settings and retry."),
                    mHasPreviousPackage);
        return false;
    }
    mStage = PlayOnDeviceStage::PreparingPackage;
    Q_EMIT StageChanged(mStage,
                        QStringLiteral("Preparing demo package"),
                        QStringLiteral("Capturing %1 and cooking %2 (%3) for %4…")
                            .arg(mSnapshot.RelativeWorld,
                                 mSnapshot.Graph.GraphManifestPath,
                                 mSnapshot.Graph.Configuration,
                                 settings.GetPlatform() == PlayOnDevicePlatform::Android
                                     ? QStringLiteral("Android Vulkan")
                                     : QStringLiteral("iPadOS Metal")));
    startProcess(resolvePythonPath(), mSnapshot.ToolingRoot, prepareArguments);
    return true;
#endif
}

bool PlayOnDeviceJob::StartReinstall(const PlayOnDeviceSnapshot& snapshot, const PlayOnDeviceSettings& settings)
{
    if (IsActive() == true)
    {
        return false;
    }
#if defined(Q_OS_WASM)
    Q_UNUSED(snapshot);
    Q_UNUSED(settings);
    emitFailure(PlayOnDeviceStatus::Failed,
                QStringLiteral("reinstall"),
                QStringLiteral("Play on Device is not available in the browser editor."),
                QStringLiteral("Open this project in the desktop Editor."),
                false);
    return false;
#else
    if (settings.DeviceHandle.trimmed().isEmpty() == true)
    {
        emitFailure(PlayOnDeviceStatus::Blocked,
                    QStringLiteral("select"),
                    QStringLiteral("Select the connected device before reinstalling the previous demo."),
                    {},
                    true);
        return false;
    }
    mSnapshot = snapshot;
    mSettings = settings;
    mPrepared = {};
    mLastDeployEvent = {};
    mActiveDeployStage.clear();
    mLogLines.clear();
    mStandardOutput.clear();
    mLineBuffer.clear();
    mStandardError.clear();
    mIsCancelled = false;
    mHasInstallStarted = false;
    mDidForceKill = false;
    mHasPreviousPackage = true;
    mStage = PlayOnDeviceStage::Reinstalling;
    const QString script = resolveDeployScript();
    if (QFileInfo(script).isFile() == false)
    {
        mStage = PlayOnDeviceStage::Idle;
        emitFailure(PlayOnDeviceStatus::ToolMissing,
                    QStringLiteral("tools"),
                    QStringLiteral("mobile_deploy.py was not found at %1.").arg(script),
                    QStringLiteral("Check the Editor tooling root and try again."),
                    true);
        return false;
    }
    const QStringList arguments = BuildMobileDeployReinstallArguments(script, mSnapshot, mSettings);
    Q_EMIT StageChanged(
        mStage,
        QStringLiteral("Reinstalling previous demo"),
        QStringLiteral("Installing the last verified signed package on %1…").arg(mSettings.DeviceHandle.trimmed()));
    startProcess(resolvePythonPath(), mSnapshot.ToolingRoot, arguments);
    return true;
#endif
}

void PlayOnDeviceJob::Cancel()
{
#if !defined(Q_OS_WASM)
    if (mProcessOrNull == nullptr)
    {
        return;
    }
    mIsCancelled = true;
    Q_EMIT StageChanged(mStage,
                        QStringLiteral("Cancelling…"),
                        QStringLiteral("Stopping the active step and checking whether the device changed…"));
    mProcessOrNull->terminate();
    if (mKillTimerOrNull == nullptr)
    {
        mKillTimerOrNull = new QTimer(this);
        mKillTimerOrNull->setSingleShot(true);
        connect(mKillTimerOrNull, &QTimer::timeout, this, [this]() {
            if (mProcessOrNull != nullptr)
            {
                mDidForceKill = true;
                mProcessOrNull->kill();
            }
        });
    }
    mKillTimerOrNull->start(mHasInstallStarted == true ? CANCEL_INSTALL_KILL_GRACE_MILLISECONDS
                                                       : CANCEL_KILL_GRACE_MILLISECONDS);
#endif
}

bool PlayOnDeviceJob::WaitForFinished(int32 milliseconds)
{
#if !defined(Q_OS_WASM)
    if (mProcessOrNull != nullptr)
    {
        static_cast<void>(mProcessOrNull->waitForFinished(milliseconds));
    }
    return mProcessOrNull == nullptr;
#else
    Q_UNUSED(milliseconds);
    return true;
#endif
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): Python interpreter path, then the tooling checkout root
void PlayOnDeviceJob::startProcess(const QString& pythonPath, const QString& toolingRoot, const QStringList& arguments)
{
#if !defined(Q_OS_WASM)
    mProcessOrNull = new QProcess(this);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    const QString pythonPackage = QDir(toolingRoot).filePath(QStringLiteral("scripts/python"));
    if (toolingRoot.isEmpty() == false)
    {
        environment.insert(QStringLiteral("PYTHONPATH"), pythonPackage);
    }
    environment.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    mProcessOrNull->setProcessEnvironment(environment);
    connect(mProcessOrNull, &QProcess::readyReadStandardOutput, this, &PlayOnDeviceJob::handleStandardOutput);
    connect(mProcessOrNull, &QProcess::readyReadStandardError, this, [this]() {
        if (mProcessOrNull != nullptr)
        {
            mStandardError.append(mProcessOrNull->readAllStandardError());
        }
    });
    connect(mProcessOrNull, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus exitStatus) {
        handleProcessFinished(exitCode, exitStatus == QProcess::CrashExit);
    });
    connect(mProcessOrNull, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
        {
            handleProcessFinished(-1, true);
        }
    });
    mProcessOrNull->start(pythonPath, arguments);
#else
    Q_UNUSED(pythonPath);
    Q_UNUSED(toolingRoot);
    Q_UNUSED(arguments);
#endif
}

void PlayOnDeviceJob::startDeployStep()
{
#if !defined(Q_OS_WASM)
    mStage = PlayOnDeviceStage::Deploying;
    mStandardOutput.clear();
    mLineBuffer.clear();
    mStandardError.clear();
    mLastDeployEvent = {};
    mActiveDeployStage.clear();
    mHasInstallStarted = false;
    mDidForceKill = false;
    const QString script = resolveDeployScript();
    const QStringList arguments = BuildMobileDeployDeployArguments(script, mSnapshot, mSettings);
    Q_EMIT StageChanged(mStage,
                        QStringLiteral("Deploying to device"),
                        QStringLiteral("Staging, signing and verifying demo %1 on %2…")
                            .arg(ShortDigest(mPrepared.Identity), mSettings.DeviceHandle.trimmed()));
    startProcess(resolvePythonPath(), mSnapshot.ToolingRoot, arguments);
#endif
}

void PlayOnDeviceJob::handleStandardOutput()
{
#if !defined(Q_OS_WASM)
    if (mProcessOrNull == nullptr)
    {
        return;
    }
    const QByteArray chunk = mProcessOrNull->readAllStandardOutput();
    mStandardOutput.append(chunk);
    if (mStage != PlayOnDeviceStage::Deploying && mStage != PlayOnDeviceStage::Reinstalling)
    {
        return;
    }
    mLineBuffer.append(chunk);
    qsizetype newline = mLineBuffer.indexOf('\n');
    while (newline >= 0)
    {
        const QByteArray line = mLineBuffer.left(newline);
        mLineBuffer.remove(0, newline + 1);
        PlayOnDeviceEvent event;
        if (ParseMobileDeployEventLine(line, event) == true)
        {
            if (event.IsStage == true)
            {
                mActiveDeployStage = event.Stage;
                if (IsDeviceMutationStage(event.Stage) == true)
                {
                    mHasInstallStarted = true;
                }
                const QString lineText =
                    event.Message.isEmpty() == false
                        ? QStringLiteral("%1: %2 — %3").arg(event.Stage, event.Status, event.Message)
                        : QStringLiteral("%1: %2").arg(event.Stage, event.Status);
                mLogLines.append(lineText);
                while (mLogLines.size() > MAX_LOG_LINES)
                {
                    mLogLines.removeFirst();
                }
                Q_EMIT StageChanged(mStage, DescribeStageTitle(event.Stage), lineText);
            }
            if (event.IsResult == true)
            {
                mLastDeployEvent = event;
            }
        }
        newline = mLineBuffer.indexOf('\n');
    }
#endif
}

void PlayOnDeviceJob::handleProcessFinished(int exitCode, bool isCrashed)
{
#if !defined(Q_OS_WASM)
    if (mKillTimerOrNull != nullptr)
    {
        mKillTimerOrNull->stop();
    }
    if (mProcessOrNull != nullptr)
    {
        handleStandardOutput();
        mStandardError.append(mProcessOrNull->readAllStandardError());
        mProcessOrNull->disconnect(this);
        mProcessOrNull->deleteLater();
        mProcessOrNull = nullptr;
    }
    const PlayOnDeviceStage finishedStage = mStage;
    if (finishedStage == PlayOnDeviceStage::ListingDevices)
    {
        finishDevices(exitCode, isCrashed);
        return;
    }
    if (finishedStage == PlayOnDeviceStage::PreparingPackage)
    {
        finishPrepare(exitCode, isCrashed);
        return;
    }
    if (finishedStage == PlayOnDeviceStage::Deploying || finishedStage == PlayOnDeviceStage::Reinstalling)
    {
        finishDeployOrReinstall(exitCode, isCrashed, finishedStage == PlayOnDeviceStage::Reinstalling);
    }
#else
    Q_UNUSED(exitCode);
    Q_UNUSED(isCrashed);
#endif
}

void PlayOnDeviceJob::finishDevices(int exitCode, bool isCrashed)
{
#if !defined(Q_OS_WASM)
    mStage = PlayOnDeviceStage::Idle;
    QList<PlayOnDeviceDevice> devices;
    QString error;
    const bool isParsed = ParseMobileDeployDevicesOutput(mStandardOutput, devices, error);
    if (isCrashed == true && isParsed == false)
    {
        Q_EMIT DevicesListed(
            false,
            {},
            QStringLiteral("Device listing stopped unexpectedly. %1").arg(ExtractTail(mStandardError)));
        return;
    }
    if (exitCode == 0 && isParsed == true)
    {
        int32 readyCount = 0;
        for (const PlayOnDeviceDevice& device : devices)
        {
            if (device.IsReady == true)
            {
                ++readyCount;
            }
        }
        const QString summary =
            QStringLiteral("%1 ready of %2 connected device(s).").arg(readyCount).arg(devices.size());
        Q_EMIT DevicesListed(true,
                             devices,
                             error.isEmpty() == true ? summary : QStringLiteral("%1 %2").arg(summary, error));
        return;
    }
    Q_EMIT DevicesListed(false, devices, error.isEmpty() == false ? error : ExtractTail(mStandardError));
#else
    Q_UNUSED(exitCode);
    Q_UNUSED(isCrashed);
#endif
}

void PlayOnDeviceJob::finishPrepare(int exitCode, bool isCrashed)
{
#if !defined(Q_OS_WASM)
    cleanupRequestDirectory();
    if (mIsCancelled == true || exitCode == PLAY_ON_DEVICE_EXIT_CANCELLED)
    {
        mStage = PlayOnDeviceStage::Idle;
        emitFailure(PlayOnDeviceStatus::Cancelled,
                    QStringLiteral("prepare"),
                    QStringLiteral("Cancelled during preparation. Staging was discarded and the device was not "
                                   "changed."),
                    QStringLiteral("Start Play on Device again when ready."),
                    mHasPreviousPackage);
        return;
    }
    PlayOnDevicePreparedResult prepared;
    QString error;
    const bool isParsed = ParseDevicePrepareOutput(mStandardOutput, prepared, error);
    if (exitCode != 0 || isCrashed == true || isParsed == false)
    {
        mStage = PlayOnDeviceStage::Idle;
        const QString tail = ExtractTail(mStandardError);
        const QString summary =
            error.isEmpty() == false
                ? error
                : (tail.isEmpty() == false ? tail : QStringLiteral("Play on Device preparation failed."));
        emitFailure(PlayOnDeviceStatus::Failed,
                    QStringLiteral("prepare"),
                    summary,
                    QStringLiteral("The previous demo and desktop viewport were kept. Fix the reported issue and "
                                   "retry."),
                    mHasPreviousPackage);
        return;
    }
    mPrepared = prepared;
    mHasPreviousPackage = mHasPreviousPackage == true || prepared.PreviousIdentity.isEmpty() == false;
    mLogLines.append(QStringLiteral("prepare: passed — demo %1 (%2 shaders)")
                         .arg(ShortDigest(prepared.Identity))
                         .arg(prepared.ShaderCount));
    startDeployStep();
#else
    Q_UNUSED(exitCode);
    Q_UNUSED(isCrashed);
#endif
}

void PlayOnDeviceJob::finishDeployOrReinstall(int exitCode, bool isCrashed, bool isReinstall)
{
#if !defined(Q_OS_WASM)
    if (mLineBuffer.trimmed().isEmpty() == false)
    {
        PlayOnDeviceEvent trailing;
        if (ParseMobileDeployEventLine(mLineBuffer, trailing) == true && trailing.IsResult == true)
        {
            mLastDeployEvent = foundation::Move(trailing);
        }
        mLineBuffer.clear();
    }
    mStage = PlayOnDeviceStage::Idle;
    PlayOnDeviceStatus status = ClassifyMobileDeployExitStatus(exitCode, mLastDeployEvent);
    if (mLastDeployEvent.IsResult == false && (mHasInstallStarted == true || mDidForceKill == true))
    {
        status = PlayOnDeviceStatus::InstallUnknown;
    }
    if (isCrashed == true && status == PlayOnDeviceStatus::ReadyToUnplug)
    {
        status = PlayOnDeviceStatus::Failed;
    }
    if (mIsCancelled == true && status != PlayOnDeviceStatus::InstallUnknown &&
        status != PlayOnDeviceStatus::ReadyToUnplug)
    {
        status = PlayOnDeviceStatus::Cancelled;
    }
    const QString demoIdentity =
        mPrepared.Identity.isEmpty() == false ? mPrepared.Identity : mLastDeployEvent.DemoPackage;
    const QString graphGeneration =
        mPrepared.Generation.isEmpty() == false ? mPrepared.Generation : mLastDeployEvent.DemoGraph;
    const QString revision = mSnapshot.DescribeRevision();
    QString summary;
    QString repair = mLastDeployEvent.Repair;
    if (status == PlayOnDeviceStatus::ReadyToUnplug)
    {
        summary = isReinstall == true
                      ? QStringLiteral("Previous demo reinstalled and verified on %1. Ready to unplug.")
                            .arg(mSettings.DeviceHandle.trimmed())
                      : QStringLiteral("Demo %1 presented its first matching frame on %2. Ready to unplug.")
                            .arg(ShortDigest(demoIdentity), mSettings.DeviceHandle.trimmed());
    }
    else if (status == PlayOnDeviceStatus::InstallUnknown)
    {
        summary = mLastDeployEvent.Reason.isEmpty() == false
                      ? mLastDeployEvent.Reason
                      : QStringLiteral("Installation stopped after starting; the installed demo revision on the "
                                       "device is unknown.");
        if (repair.isEmpty() == true)
        {
            repair = QStringLiteral("Reconnect the device and choose Retry or Reinstall Previous Demo.");
        }
    }
    else if (status == PlayOnDeviceStatus::Cancelled)
    {
        summary = mLastDeployEvent.Reason.isEmpty() == false
                      ? mLastDeployEvent.Reason
                      : QStringLiteral("Cancelled before install completed. The desktop viewport was kept.");
    }
    else
    {
        summary = mLastDeployEvent.Reason.isEmpty() == false ? mLastDeployEvent.Reason : ExtractTail(mStandardError);
        if (summary.isEmpty() == true)
        {
            summary = isReinstall == true ? QStringLiteral("Reinstalling the previous demo failed.")
                                          : QStringLiteral("Deployment to the selected device failed.");
        }
    }
    const PlayOnDeviceOutcome outcome
    {
        .Status = status,
        .Stage = mLastDeployEvent.Stage.isEmpty() == false
                     ? mLastDeployEvent.Stage
                     : (mActiveDeployStage.isEmpty() == false
                            ? mActiveDeployStage
                            : (isReinstall == true ? QStringLiteral("reinstall") : QStringLiteral("deploy"))),
        .Summary = summary,
        .Repair = repair,
        .DemoIdentity = demoIdentity,
        .GraphGeneration = graphGeneration,
        .GraphSettings = mPrepared.SettingsSummary,
        .BuildIdentity = mLastDeployEvent.Build,
        .LaunchNonce = mLastDeployEvent.Launch,
        .VerifiedAt = status == PlayOnDeviceStatus::ReadyToUnplug
                          ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                          : QString(),
        .WorldPath = mPrepared.WorldPath.isEmpty() == false ? mPrepared.WorldPath : mSnapshot.RelativeWorld,
        .GraphManifest =
            mPrepared.GraphManifest.isEmpty() == false ? mPrepared.GraphManifest : mSnapshot.Graph.GraphManifestPath,
        .Configuration =
            mPrepared.Configuration.isEmpty() == false ? mPrepared.Configuration : mSnapshot.Graph.Configuration,
        .Revision = revision,
        .HasAppliedEdits = mPrepared.HasAppliedEdits == true || mSnapshot.HasUnsavedAppliedEdits == true,
        .CanReinstallPrevious = mHasPreviousPackage == true || mLastDeployEvent.Retained.isEmpty() == false ||
                                status == PlayOnDeviceStatus::InstallUnknown,
        .Details = mLogLines.join(QLatin1Char('\n')),
    };
    Q_EMIT Finished(outcome);
#else
    Q_UNUSED(exitCode);
    Q_UNUSED(isCrashed);
    Q_UNUSED(isReinstall);
#endif
}

void PlayOnDeviceJob::emitFailure(PlayOnDeviceStatus status,
                                  const QString& stage,
                                  const QString& summary,
                                  const QString& repair,
                                  bool canReinstallPrevious)
{
    const PlayOnDeviceOutcome outcome
    {
        .Status = status,
        .Stage = stage,
        .Summary = summary,
        .Repair = repair,
        .DemoIdentity = {},
        .GraphGeneration = {},
        .GraphSettings = {},
        .BuildIdentity = {},
        .LaunchNonce = {},
        .VerifiedAt = {},
        .WorldPath = mSnapshot.RelativeWorld,
        .GraphManifest = mSnapshot.Graph.GraphManifestPath,
        .Configuration = mSnapshot.Graph.Configuration,
        .Revision = mSnapshot.DescribeRevision(),
        .HasAppliedEdits = mSnapshot.HasUnsavedAppliedEdits,
        .CanReinstallPrevious = canReinstallPrevious,
        .Details = mLogLines.join(QLatin1Char('\n')),
    };
    Q_EMIT Finished(outcome);
}
} // namespace ludus::editor
