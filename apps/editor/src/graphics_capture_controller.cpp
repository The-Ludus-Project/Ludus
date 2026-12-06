#include "internal/graphics_capture_controller.h"
#include "internal/render_preview.h"

#include <ludus/foundation/base/config.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/hosted_capture.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QUuid>

namespace ludus::editor
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace
{
constexpr int32 POLL_MILLISECONDS = 16;
/// Polls an arming request waits for the device to close its open frame, about two seconds.
constexpr uint32 MAX_ARMING_POLLS = 125;
/// Time a hosted game has beyond its capture deadline to report a terminal state, in milliseconds.
constexpr uint64 HOSTED_REPORT_GRACE_MILLISECONDS = 5000;
/// Interval at which a standalone capture looks for its manifest, in milliseconds.
constexpr int STANDALONE_WATCH_MILLISECONDS = 250;
/// Time Play has to start a standalone capture's job, in milliseconds; a World save may come first.
constexpr int STANDALONE_START_MILLISECONDS = 300'000;
/// Editor preference: start Play with Metal's capture layer.
constexpr const char* HOSTED_CAPTURE_LAYER_SETTING = "graphicsCapture/playCaptureLayer";

/// Copy UTF-8 text into a target field; false when it does not fit with its terminator.
[[nodiscard]] bool CopyTargetText(const QString& text,
                                  StaticArray<char, rhi::GRAPHICS_CAPTURE_TARGET_TEXT_BYTES>& outText)
{
    const QByteArray bytes = text.toUtf8();
    if (static_cast<usize>(bytes.size()) >= rhi::GRAPHICS_CAPTURE_TARGET_TEXT_BYTES)
    {
        return false;
    }
    outText = {};
    for (qsizetype i = 0; i < bytes.size(); ++i)
    {
        outText[static_cast<usize>(i)] = bytes[i];
    }
    return true;
}
[[nodiscard]] QString GetText(const char* text)
{
    return QString::fromUtf8(text);
}
[[nodiscard]] QString DescribeTool(rhi::GraphicsCaptureTool tool)
{
    switch (tool)
    {
        case rhi::GraphicsCaptureTool::None:
            return QStringLiteral("no capture tool");
        case rhi::GraphicsCaptureTool::Metal:
            return QStringLiteral("Metal capture (Xcode)");
        case rhi::GraphicsCaptureTool::RenderDoc:
            return QStringLiteral("RenderDoc");
    }
    return QStringLiteral("unknown tool");
}
[[nodiscard]] QString DescribeBackend(rhi::Backend backend)
{
    switch (backend)
    {
        case rhi::Backend::Vulkan:
            return QStringLiteral("Vulkan");
        case rhi::Backend::WebGPU:
            return QStringLiteral("WebGPU");
        case rhi::Backend::WebGL2:
            return QStringLiteral("WebGL 2");
        case rhi::Backend::Metal:
            return QStringLiteral("Metal");
        case rhi::Backend::Direct3D12:
            return QStringLiteral("Direct3D 12");
    }
    return QStringLiteral("unknown backend");
}
[[nodiscard]] bool IsSameTarget(const GraphicsCaptureTargetOption& left,
                                const GraphicsCaptureTargetOption& right) noexcept
{
    return left.Role == right.Role && left.ProducerIdentity == right.ProducerIdentity &&
           left.SurfaceGeneration == right.SurfaceGeneration;
}
/// The artifact a hosted game's manifest names, inside the request directory; empty when the
/// manifest is missing, unreadable or names a path outside the directory.
[[nodiscard]] QString GetManifestArtifact(const QString& directory, QString& outManifest)
{
    const QDir requestDirectory(directory);
    const QStringList manifests =
        requestDirectory.entryList({QStringLiteral("*.manifest.json")}, QDir::Files, QDir::Name);
    if (manifests.size() != 1)
    {
        return {};
    }
    QFile file(requestDirectory.filePath(manifests.first()));
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    const QString artifact =
        QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("artifact")).toString();
    // The game wrote the manifest: accept only a plain name inside the request directory.
    if (artifact.isEmpty() == true || artifact.contains(QLatin1Char('/')) == true ||
        artifact.contains(QLatin1Char('\\')) == true || artifact == QStringLiteral("..") ||
        QFileInfo::exists(requestDirectory.filePath(artifact)) == false)
    {
        return {};
    }
    outManifest = requestDirectory.filePath(manifests.first());
    return requestDirectory.filePath(artifact);
}

[[nodiscard]] rhi::GraphicsCaptureReport MakeHostedReport(const platform::HostedCaptureReport& hosted,
                                                          uint64 producerIdentity)
{
    rhi::GraphicsCaptureReport report;
    report.State = rhi::GetGraphicsCaptureState(hosted.State);
    report.Error = rhi::GetGraphicsCaptureError(hosted.Error);
    report.Tool = rhi::GetGraphicsCaptureTool(hosted.Tool);
    report.Target.Role = rhi::GraphicsCaptureTargetRole::HostedProducer;
    report.Target.ProducerIdentity = producerIdentity;
    report.RequestedFrame = hosted.RequestedFrame;
    report.CapturedFrame = hosted.CapturedFrame;
    report.SkippedFrames = hosted.SkippedFrames;
    report.IsArtifactPreserved = hosted.IsArtifactPreserved;
    report.IsManifestPublished = hosted.IsManifestPublished;
    report.HostedGeneration = hosted.HostedGeneration;
    report.HostedSequence = hosted.HostedSequence;
    return report;
}
} // namespace

GraphicsCaptureController::GraphicsCaptureController(RenderPreview* preview, QObject* parentOrNull)
    : QObject(parentOrNull), mPreview(preview)
{
    mTimer.setInterval(POLL_MILLISECONDS);
    connect(&mTimer, &QTimer::timeout, this, &GraphicsCaptureController::Poll);
    connect(&mHosted, &HostedCaptureClient::Changed, this, &GraphicsCaptureController::updateHosted);
    mHostedDeadline.setSingleShot(true);
    connect(&mHostedDeadline, &QTimer::timeout, this, [this]() {
        if (mIsHostedRequest == true && IsBusy() == true)
        {
            // Ask the game to stop, and stop waiting; finishHosted() reports the timeout.
            static_cast<void>(mHosted.Cancel());
            mHosted.Abandon();
        }
    });
    mStandaloneWatch.setInterval(STANDALONE_WATCH_MILLISECONDS);
    connect(&mStandaloneWatch, &QTimer::timeout, this, [this]() {
        if (mIsStandaloneRequest == true && IsBusy() == true)
        {
            static_cast<void>(finishStandaloneFromManifest());
        }
    });
    mStandaloneStart.setSingleShot(true);
    connect(&mStandaloneStart, &QTimer::timeout, this, [this]() {
        if (mIsStandaloneRequest == true && IsBusy() == true && mIsStandaloneLaunched == false)
        {
            EndStandaloneLaunch(QStringLiteral("Play did not start the World in its own window. Check the status "
                                               "bar, then capture again."));
        }
    });
    connectPreview();
}

GraphicsCaptureController::~GraphicsCaptureController()
{
    if (mIsHostedRequest == true && mHosted.IsActive() == true)
    {
        static_cast<void>(mHosted.Cancel());
        return;
    }
    if (mState == GraphicsCaptureControlState::Active)
    {
        static_cast<void>(rhi::CancelGraphicsCapture(mIdentity));
    }
}

void GraphicsCaptureController::connectPreview()
{
    disconnect(mDeviceStopping);
    disconnect(mDeviceChanged);
    mListedDeviceSerial = 0;
    if (mPreview.isNull() == true)
    {
        return;
    }
    mListedDeviceSerial = mPreview->GetDeviceSerial();
    // An admitted or replaced device changes the viewport target's generation; announce it, so a list
    // shown before the device was ready never offers the earlier generation.
    mDeviceChanged = connect(mPreview.data(), &RenderPreview::Changed, this, [this]() {
        if (mPreview.isNull() == false && mPreview->GetDeviceSerial() != mListedDeviceSerial)
        {
            mListedDeviceSerial = mPreview->GetDeviceSerial();
            Q_EMIT Changed();
        }
    });
    // A request still waiting for a frame boundary has not reached the RHI; the device it
    // was selected for is going away, so it ends here. An admitted request is ended by the
    // RHI (SessionEnded) and its terminal report stays readable. A game's request, hosted or
    // standalone, is captured on the game's own device, which the viewport device does not own.
    mDeviceStopping = connect(mPreview.data(), &RenderPreview::DeviceStopping, this, [this]() {
        if (mState == GraphicsCaptureControlState::Arming && mIsHostedRequest == false && mIsStandaloneRequest == false)
        {
            finish(GraphicsCaptureControlState::Failed,
                   QStringLiteral("The viewport device stopped before the capture was armed. Select the "
                                  "editor scene viewport again, then Capture."));
        }
        Q_EMIT Changed();
    });
}

bool GraphicsCaptureController::SetPreviewSource(RenderPreview* preview)
{
    if (IsBusy() == true)
    {
        return mPreview.data() == preview;
    }
    if (mPreview.data() != preview)
    {
        mPreview = preview;
        connectPreview();
        Q_EMIT Changed();
    }
    return true;
}

void GraphicsCaptureController::SetHostedTarget(HostedCaptureTarget* targetOrNull, const QString& producerName)
{
    mHostedName = producerName;
    // Emits Changed through updateHosted().
    mHosted.SetTarget(targetOrNull);
}

bool GraphicsCaptureController::IsHostedCaptureLayerEnabled()
{
    return QSettings().value(QLatin1String(HOSTED_CAPTURE_LAYER_SETTING), false).toBool();
}

void GraphicsCaptureController::SetHostedCaptureLayerEnabled(bool isEnabled)
{
    if (IsHostedCaptureLayerEnabled() == isEnabled)
    {
        return;
    }
    QSettings().setValue(QLatin1String(HOSTED_CAPTURE_LAYER_SETTING), isEnabled);
    Q_EMIT HostedCaptureLayerChanged(isEnabled);
    Q_EMIT Changed();
}

const HostedCaptureClient& GraphicsCaptureController::GetHostedClient() const noexcept
{
    return mHosted;
}

QString GraphicsCaptureController::describeHostedError(rhi::GraphicsCaptureError error, rhi::GraphicsCaptureTool tool)
{
    switch (error)
    {
        case rhi::GraphicsCaptureError::RestartRequired:
        case rhi::GraphicsCaptureError::ToolUnavailable:
            if (tool == rhi::GraphicsCaptureTool::Metal)
            {
                return IsHostedCaptureLayerEnabled() == true
                           ? QStringLiteral("The game started before GPU capture was enabled for Play. Stop and "
                                            "start Play again, then Capture.")
                           : QStringLiteral("Metal capture is off in this game. Turn on Enable GPU capture in Play, "
                                            "then stop and start Play again.");
            }
            return QStringLiteral("RenderDoc is not attached to the game. Stop Play, launch the game from "
                                  "RenderDoc (API 1.4.0 or newer) and capture it there.");
        case rhi::GraphicsCaptureError::InvalidTarget:
            return QStringLiteral("The game's GPU device is not ready. Wait for the game to draw, then Capture.");
        case rhi::GraphicsCaptureError::InvalidDestination:
            return QStringLiteral("The game was started without the project's capture directory, or cannot "
                                  "write to it. Check that out/ is writable, then stop and start Play again.");
        case rhi::GraphicsCaptureError::DeadlineExceeded:
            return QStringLiteral("The game drew no frame before the deadline. Keep the World viewport visible so "
                                  "the game draws, then Capture.");
        case rhi::GraphicsCaptureError::DeviceLost:
        case rhi::GraphicsCaptureError::SessionEnded:
            return QStringLiteral("The game's GPU device stopped before the capture finished. Capture again once "
                                  "the game draws.");
        case rhi::GraphicsCaptureError::FrameFailed:
            return QStringLiteral("The game's captured frame failed to submit. The last drawable view is kept; "
                                  "Capture again.");
        default:
            return DescribeError(error, tool);
    }
}

void GraphicsCaptureController::SetWorldIdentity(const QString& world)
{
    mWorld = world;
}

void GraphicsCaptureController::SetProjectRoot(const QString& root)
{
    mProjectRoot = root;
}

void GraphicsCaptureController::SetBusyReason(const QString& reason)
{
    if (mBusyReason != reason)
    {
        mBusyReason = reason;
        Q_EMIT Changed();
    }
}

QString GraphicsCaptureController::DescribeRole(rhi::GraphicsCaptureTargetRole role)
{
    switch (role)
    {
        case rhi::GraphicsCaptureTargetRole::Unspecified:
            return QStringLiteral("No target");
        case rhi::GraphicsCaptureTargetRole::EditorViewport:
            return QStringLiteral("Editor scene viewport");
        case rhi::GraphicsCaptureTargetRole::HostedProducer:
            return QStringLiteral("Game playing in the viewport");
        case rhi::GraphicsCaptureTargetRole::EditorCompositor:
            return QStringLiteral("Editor compositor");
        case rhi::GraphicsCaptureTargetRole::Standalone:
            return QStringLiteral("Standalone application");
    }
    return QStringLiteral("Unknown target");
}

QString GraphicsCaptureController::DescribeError(rhi::GraphicsCaptureError error, rhi::GraphicsCaptureTool tool)
{
    switch (error)
    {
        case rhi::GraphicsCaptureError::None:
            return {};
        case rhi::GraphicsCaptureError::InvalidTarget:
            return QStringLiteral("The viewport device is not ready. Wait for the viewport to draw, then Capture.");
        case rhi::GraphicsCaptureError::InvalidRequest:
            return QStringLiteral("The capture request was refused as malformed. Shorten the World or target name.");
        case rhi::GraphicsCaptureError::InvalidState:
            return QStringLiteral("The device was inside a frame. Capture again.");
        case rhi::GraphicsCaptureError::UnsupportedBackend:
            return QStringLiteral("This backend has no capture adapter in this build. Capture with Xcode on "
                                  "macOS/Metal or RenderDoc on Linux/Vulkan and Windows/D3D12.");
        case rhi::GraphicsCaptureError::ToolUnavailable:
        case rhi::GraphicsCaptureError::RestartRequired:
            if (tool == rhi::GraphicsCaptureTool::Metal)
            {
                return QStringLiteral("Metal capture is not enabled in this process. Quit the editor and "
                                      "relaunch it with MTL_CAPTURE_ENABLED=1 in its environment.");
            }
            return QStringLiteral("RenderDoc is not attached to this process. Quit the editor and launch it "
                                  "from RenderDoc (API 1.4.0 or newer).");
        case rhi::GraphicsCaptureError::Busy:
            return QStringLiteral("Another capture, or a capture started in Xcode or RenderDoc, is active. "
                                  "Finish it, then Capture.");
        case rhi::GraphicsCaptureError::InvalidDestination:
            return QStringLiteral("The capture directory cannot be written. Check that the project's out/ "
                                  "folder is writable, then Capture.");
        case rhi::GraphicsCaptureError::DeadlineExceeded:
            return QStringLiteral("No frame was drawn before the deadline. Show the viewport so it draws, "
                                  "then Capture.");
        case rhi::GraphicsCaptureError::DeviceLost:
            return QStringLiteral("The GPU device was lost. The viewport restarts its device; select the "
                                  "target again, then Capture.");
        case rhi::GraphicsCaptureError::SessionEnded:
            return QStringLiteral("The viewport device stopped before the capture finished. Select the "
                                  "target again, then Capture.");
        case rhi::GraphicsCaptureError::FrameFailed:
            return QStringLiteral("The captured frame failed to submit. The last drawn view is kept; "
                                  "Capture again after the viewport draws.");
        case rhi::GraphicsCaptureError::NativeCaptureFailed:
            return QStringLiteral("The capture tool reported a failure (see details). Capture again.");
        case rhi::GraphicsCaptureError::ManifestFailed:
            return QStringLiteral("The capture was saved, but its manifest could not be written. The artifact "
                                  "is kept; reveal it to inspect it.");
        case rhi::GraphicsCaptureError::StaleIdentity:
            return QStringLiteral("The capture request is no longer known. Capture again.");
    }
    return QStringLiteral("Unknown capture failure. Capture again.");
}

GraphicsCaptureTargetOption GraphicsCaptureController::describeViewport() const
{
    return describeDeviceTarget(rhi::GraphicsCaptureTargetRole::EditorViewport);
}

GraphicsCaptureTargetOption GraphicsCaptureController::describeDeviceTarget(rhi::GraphicsCaptureTargetRole role) const
{
    GraphicsCaptureTargetOption option;
    option.Role = role;
    option.Label = DescribeRole(option.Role);
    option.ProducerIdentity = static_cast<uint64>(QCoreApplication::applicationPid());
    if (mPreview.isNull() == true || mPreview->HasDevice() == false)
    {
        option.Capability = QStringLiteral("No device");
        option.Reason = QStringLiteral("The viewport has no GPU device. Open a World so the viewport draws.");
        return option;
    }
    option.SurfaceGeneration = mPreview->GetDeviceSerial();
    rhi::DeviceInfo device;
    rhi::GraphicsCaptureCapabilities capabilities;
    if (rhi::GetDeviceInfo(mPreview->GetDevice(), device) != rhi::DeviceStatus::Ready ||
        rhi::GetGraphicsCaptureCapabilities(mPreview->GetDevice(), capabilities) != rhi::GraphicsCaptureError::None)
    {
        option.Capability = QStringLiteral("Device not ready");
        option.Reason = DescribeError(rhi::GraphicsCaptureError::InvalidTarget, rhi::GraphicsCaptureTool::None);
        return option;
    }
    const QString backend = DescribeBackend(device.Startup.SelectedBackend);
    const bool isCompositor = role == rhi::GraphicsCaptureTargetRole::EditorCompositor;
    option.Capability =
        QStringLiteral("%1%2 · %3 · %4")
            .arg(isCompositor == true ? QStringLiteral("Qt Quick on ") : QString(),
                 backend,
                 DescribeTool(capabilities.Tool))
            .arg(capabilities.CanCaptureFrame == true ? QStringLiteral("ready") : QStringLiteral("unavailable"));
    if (isCompositor == true && mPreview->IsCompositorAttached() == false)
    {
        // Readback presentation draws the viewport with the CPU, so no compositor frame reaches the device.
        option.Capability = QStringLiteral("No GPU compositor");
        option.Reason = QStringLiteral("The editor window does not composite on the viewport's GPU device here. "
                                       "Open the editor on a desktop with the GPU viewport to capture its "
                                       "compositor.");
        return option;
    }
    if (capabilities.CanCaptureFrame == false && capabilities.Unavailable == rhi::GraphicsCaptureError::Busy &&
        IsBusy() == true)
    {
        // This controller's own request owns the adapter.
        option.IsAvailable = true;
        return option;
    }
    option.IsAvailable = capabilities.CanCaptureFrame;
    option.Reason = DescribeError(capabilities.Unavailable, capabilities.Tool);
    return option;
}

QList<GraphicsCaptureTargetOption> GraphicsCaptureController::GetTargets() const
{
    QList<GraphicsCaptureTargetOption> targets;
    targets.append(describeViewport());
    // The compositor shares the viewport's device; it samples the game's image but not its draws.
    if (mPreview.isNull() == false && mPreview->HasDevice() == true)
    {
        targets.append(describeDeviceTarget(rhi::GraphicsCaptureTargetRole::EditorCompositor));
    }
    if (mHosted.GetProducerIdentity() != 0)
    {
        targets.append(describeHosted());
    }
    return targets;
}

GraphicsCaptureTargetOption GraphicsCaptureController::describeHosted() const
{
    GraphicsCaptureTargetOption hosted;
    hosted.Role = rhi::GraphicsCaptureTargetRole::HostedProducer;
    hosted.ProducerIdentity = mHosted.GetProducerIdentity();
    hosted.SurfaceGeneration = mHosted.GetSession();
    // The game names itself in its Query answer when the editor was not told its name.
    const QString name = mHostedName.isEmpty() == true && mHosted.HasCapability() == true
                             ? GetText(mHosted.GetCapability().ProducerName.GetData())
                             : mHostedName;
    hosted.Label =
        name.isEmpty() == true
            ? QStringLiteral("%1 (process %2)").arg(DescribeRole(hosted.Role)).arg(hosted.ProducerIdentity)
            : QStringLiteral("%1: %2 (process %3)").arg(DescribeRole(hosted.Role), name).arg(hosted.ProducerIdentity);
    if (mHosted.HasCapability() == false)
    {
        hosted.Capability = QStringLiteral("Game process · asking the game");
        hosted.Reason = QStringLiteral("Waiting for the game to say whether it can capture.");
        return hosted;
    }
    const platform::HostedCaptureReport& capability = mHosted.GetCapability();
    if (capability.Result != platform::HostedCaptureResult::Ok)
    {
        // The editor's capture of the shared image cannot show the game's draws.
        hosted.Capability = QStringLiteral("Game process · no capture support");
        hosted.Reason = QStringLiteral("This game does not answer capture requests. Select Capture in Standalone "
                                       "Window to capture the World standalone, or on Linux and Windows launch the "
                                       "game from RenderDoc.");
        return hosted;
    }
    const rhi::GraphicsCaptureTool tool = rhi::GetGraphicsCaptureTool(capability.Tool);
    const rhi::GraphicsCaptureError error = rhi::GetGraphicsCaptureError(capability.Error);
    hosted.Capability =
        QStringLiteral("Game process · %1 · %2")
            .arg(DescribeTool(tool))
            .arg(error == rhi::GraphicsCaptureError::None ? QStringLiteral("ready") : QStringLiteral("unavailable"));
    hosted.IsAvailable = error == rhi::GraphicsCaptureError::None;
    hosted.Reason = describeHostedError(error, tool);
    return hosted;
}

void GraphicsCaptureController::SelectTarget(const GraphicsCaptureTargetOption& target)
{
    mSelected = target;
    mHasSelection = true;
    Q_EMIT Changed();
}

const GraphicsCaptureTargetOption& GraphicsCaptureController::GetSelectedTarget() const noexcept
{
    return mSelected;
}

QString GraphicsCaptureController::GetSelectionProblem() const
{
    if (mHasSelection == false)
    {
        return QStringLiteral("Select a capture target.");
    }
    if (mBusyReason.isEmpty() == false)
    {
        return mBusyReason;
    }
    for (const GraphicsCaptureTargetOption& target : GetTargets())
    {
        if (target.Role != mSelected.Role)
        {
            continue;
        }
        if (IsSameTarget(target, mSelected) == false)
        {
            return QStringLiteral("%1 was replaced after you selected it (process %2, generation %3 is now "
                                  "process %4, generation %5). Select it again to capture the current one.")
                .arg(mSelected.Label)
                .arg(mSelected.ProducerIdentity)
                .arg(mSelected.SurfaceGeneration)
                .arg(target.ProducerIdentity)
                .arg(target.SurfaceGeneration);
        }
        return target.IsAvailable == true ? QString() : target.Reason;
    }
    return QStringLiteral("%1 is no longer running. Select another target.").arg(mSelected.Label);
}

bool GraphicsCaptureController::Capture()
{
    if (IsBusy() == true)
    {
        mStatus = QStringLiteral("A capture is already in progress. Cancel it or wait for it to finish.");
        Q_EMIT Changed();
        return false;
    }
    const QString problem = GetSelectionProblem();
    if (problem.isEmpty() == false)
    {
        refuse(problem);
        return false;
    }
    if (mSelected.Role == rhi::GraphicsCaptureTargetRole::HostedProducer)
    {
        return captureHosted();
    }
    mIsHostedRequest = false;
    mIsStandaloneRequest = false;
    rhi::GraphicsCaptureTarget target;
    target.Role = mSelected.Role;
    target.ProducerIdentity = mSelected.ProducerIdentity;
    target.SurfaceGeneration = mSelected.SurfaceGeneration;
    // Record the World relative to the project, so a shared manifest names no local directories.
    const QString root = mProjectRoot.isEmpty() == true ? QDir::currentPath() : mProjectRoot;
    QString world = mWorld;
    if (world.isEmpty() == false && QDir::isAbsolutePath(world) == true)
    {
        const QString relative = QDir(root).relativeFilePath(world);
        world = relative.startsWith(QStringLiteral("..")) == true ? QFileInfo(world).fileName() : relative;
    }
    if (CopyTargetText(mSelected.Label, target.Name) == false || CopyTargetText(world, target.World) == false)
    {
        refuse(DescribeError(rhi::GraphicsCaptureError::InvalidRequest, rhi::GraphicsCaptureTool::None));
        return false;
    }
    // A fresh request-owned directory: the RHI never overwrites, and this keeps captures apart.
    const QString directory =
        QDir(root).filePath(QStringLiteral("out/captures/%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    if (QFileInfo::exists(directory) == true || QDir().mkpath(directory) == false)
    {
        refuse(DescribeError(rhi::GraphicsCaptureError::InvalidDestination, rhi::GraphicsCaptureTool::None));
        return false;
    }
    mDirectory = QDir(directory).absolutePath();
    mArmingTarget = target;
    mArmingLabel = mSelected.Label;
    mReport = {};
    mIdentity = {};
    mState = GraphicsCaptureControlState::Arming;
    mStatus = QStringLiteral("Arming a capture of %1...").arg(mArmingLabel);
    mArmingPolls = 0;
    mTimer.start();
    Q_EMIT Changed();
    Poll();
    return true;
}

bool GraphicsCaptureController::tryArm()
{
    if (mPreview.isNull() == true || mPreview->HasDevice() == false ||
        mPreview->GetDeviceSerial() != mArmingTarget.SurfaceGeneration)
    {
        finish(GraphicsCaptureControlState::Failed,
               QStringLiteral("%1 was replaced before the capture was armed. Select it again, then Capture.")
                   .arg(mArmingLabel));
        return false;
    }
    rhi::DeviceInfo device;
    if (rhi::GetDeviceInfo(mPreview->GetDevice(), device) == rhi::DeviceStatus::Ready && device.FrameOpen == true)
    {
        ++mArmingPolls;
        if (mArmingPolls > MAX_ARMING_POLLS)
        {
            finish(GraphicsCaptureControlState::Failed,
                   QStringLiteral("The viewport device stayed inside a frame. Capture again once it draws."));
        }
        return false;
    }
#if defined(LUDUS_PLATFORM_WINDOWS)
    const QByteArray destination = mDirectory.toUtf8();
#else
    const QByteArray destination = QFile::encodeName(mDirectory);
#endif
    rhi::GraphicsCaptureRequest request;
    request.Destination = {destination.constData(), static_cast<usize>(destination.size())};
    request.Target = mArmingTarget;
    rhi::GraphicsCaptureCapabilities capabilities;
    static_cast<void>(rhi::GetGraphicsCaptureCapabilities(mPreview->GetDevice(), capabilities));
    const bool isCompositor = mArmingTarget.Role == rhi::GraphicsCaptureTargetRole::EditorCompositor;
    const rhi::GraphicsCaptureError admitted =
        isCompositor == true ? rhi::RequestExternalFrameCapture(mPreview->GetDevice(), request, mIdentity)
                             : rhi::RequestGraphicsCapture(mPreview->GetDevice(), request, mIdentity);
    if (admitted != rhi::GraphicsCaptureError::None)
    {
        mReport.Error = admitted;
        finish(GraphicsCaptureControlState::Failed, DescribeError(admitted, capabilities.Tool));
        return false;
    }
    mState = GraphicsCaptureControlState::Active;
    mStatus = QStringLiteral("Armed: capturing the next frame of %1.").arg(mArmingLabel);
    if (isCompositor == true)
    {
        // The compositor draws on demand; ask it for the frame the capture waits for.
        mPreview->RequestCompositorFrame();
    }
    return true;
}

void GraphicsCaptureController::SetStandaloneAvailability(bool isAvailable, const QString& reason)
{
    if (mIsStandaloneAvailable == isAvailable && mStandaloneReason == reason)
    {
        return;
    }
    mIsStandaloneAvailable = isAvailable;
    mStandaloneReason = reason;
    Q_EMIT Changed();
}

QString GraphicsCaptureController::GetStandaloneProblem() const
{
    if (IsBusy() == true)
    {
        return QStringLiteral("A capture is already in progress. Cancel it or wait for it to finish.");
    }
    if (mBusyReason.isEmpty() == false)
    {
        return mBusyReason;
    }
    if (mIsStandaloneAvailable == false)
    {
        return mStandaloneReason.isEmpty() == true
                   ? QStringLiteral("Open a saved built-in World with a First Person Player to capture it standalone.")
                   : mStandaloneReason;
    }
    return {};
}

bool GraphicsCaptureController::CaptureStandalone()
{
    const QString problem = GetStandaloneProblem();
    if (problem.isEmpty() == false)
    {
        refuse(problem);
        return false;
    }
    const QString root = mProjectRoot.isEmpty() == true ? QDir::currentPath() : mProjectRoot;
    const QString directory =
        QDir(root).filePath(QStringLiteral("out/captures/%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    if (QFileInfo::exists(directory) == true || QDir().mkpath(directory) == false)
    {
        refuse(DescribeError(rhi::GraphicsCaptureError::InvalidDestination, rhi::GraphicsCaptureTool::None));
        return false;
    }
    mIsHostedRequest = false;
    mIsStandaloneRequest = true;
    mIsStandaloneLaunched = false;
    mIsStandaloneCancelRequested = false;
    mDirectory = QDir(directory).absolutePath();
    mArmingLabel = DescribeRole(rhi::GraphicsCaptureTargetRole::Standalone);
    mReport = {};
    mIdentity = {};
    mState = GraphicsCaptureControlState::Arming;
    mStatus = QStringLiteral("Starting the World in its own window to capture its first playable frame...");
    mStandaloneStart.start(STANDALONE_START_MILLISECONDS);
    Q_EMIT Changed();
    Q_EMIT StandaloneCaptureRequested(mDirectory);
    return true;
}

void GraphicsCaptureController::BeginStandaloneLaunch()
{
    if (mIsStandaloneRequest == false || IsBusy() == false)
    {
        return;
    }
    mStandaloneStart.stop();
    mIsStandaloneLaunched = true;
    mState = GraphicsCaptureControlState::Active;
    mStatus = QStringLiteral("The World plays in its own window and captures its next playable frame, then closes.");
    mStandaloneWatch.start();
    Q_EMIT Changed();
}

void GraphicsCaptureController::EndStandaloneLaunch(const QString& refusal)
{
    if (mIsStandaloneRequest == false || IsBusy() == false)
    {
        return;
    }
    mIsStandaloneLaunched = false;
    mStandaloneWatch.stop();
    mStandaloneStart.stop();
    // The player publishes its manifest before it exits, so a finished job has written it by now.
    if (finishStandaloneFromManifest() == true)
    {
        return;
    }
    if (mIsStandaloneCancelRequested == true)
    {
        mIsStandaloneCancelRequested = false;
        finish(GraphicsCaptureControlState::Cancelled, QStringLiteral("Capture cancelled; nothing was saved."));
        return;
    }
    finish(GraphicsCaptureControlState::Failed,
           refusal.isEmpty() == false
               ? refusal
               : QStringLiteral("The standalone World closed without a capture. Its log in Output says why; on "
                                "macOS the player needs Metal capture, which Play turns on for this launch."));
}

bool GraphicsCaptureController::finishStandaloneFromManifest()
{
    QString manifest;
    const QString artifact = GetManifestArtifact(mDirectory, manifest);
    if (artifact.isEmpty() == true)
    {
        return false;
    }
    QFile file(manifest);
    const QJsonObject fields =
        file.open(QIODevice::ReadOnly) == true ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
    mReport = {};
    mReport.State = rhi::GraphicsCaptureState::Complete;
    mReport.Target.Role = rhi::GraphicsCaptureTargetRole::Standalone;
    mReport.Target.ProducerIdentity = static_cast<uint64>(fields.value(QStringLiteral("producerIdentity")).toInteger());
    mReport.RequestedFrame = static_cast<uint64>(fields.value(QStringLiteral("requestedFrame")).toInteger());
    mReport.CapturedFrame = static_cast<uint64>(fields.value(QStringLiteral("capturedFrame")).toInteger());
    mReport.IsArtifactPreserved = true;
    mReport.IsManifestPublished = true;
    const QString producer = fields.value(QStringLiteral("targetName")).toString();
    mLastResult =
    {
        .Directory = mDirectory,
        .Artifact = artifact,
        .Manifest = manifest,
        .TargetLabel = producer.isEmpty() == true ? mArmingLabel : producer,
        .CapturedFrame = mReport.CapturedFrame,
        .HostedSequence = 0,
    };
    finish(GraphicsCaptureControlState::Complete,
           QStringLiteral("Captured frame %1 of the standalone %2 (process %3): %4")
               .arg(mReport.CapturedFrame)
               .arg(mLastResult.TargetLabel)
               .arg(mReport.Target.ProducerIdentity)
               .arg(QDir::toNativeSeparators(artifact)));
    return true;
}

bool GraphicsCaptureController::captureHosted()
{
    // The game writes under the out/captures/ that Play gave it; the editor names the directory.
    const QString root = mProjectRoot.isEmpty() == true ? QDir::currentPath() : mProjectRoot;
    const QUuid name = QUuid::createUuid();
    const QByteArray nameBytes = name.toRfc4122();
    platform::HostedCaptureDirectoryName directoryName{};
    for (usize i = 0; i < directoryName.GetSize() && static_cast<qsizetype>(i) < nameBytes.size(); ++i)
    {
        directoryName[i] = static_cast<uint8>(nameBytes[static_cast<qsizetype>(i)]);
    }
    const QString directory = QDir(root).filePath(QStringLiteral("out/captures/%1").arg(name.toString(QUuid::Id128)));
    if (QFileInfo::exists(directory) == true || QDir().mkpath(directory) == false)
    {
        refuse(DescribeError(rhi::GraphicsCaptureError::InvalidDestination, rhi::GraphicsCaptureTool::None));
        return false;
    }
    const platform::HostedEndpointStatus sent =
        mHosted.Capture(directoryName, rhi::DEFAULT_GRAPHICS_CAPTURE_DEADLINE_MILLISECONDS);
    if (sent != platform::HostedEndpointStatus::Ok)
    {
        static_cast<void>(QDir().rmdir(directory));
        refuse(sent == platform::HostedEndpointStatus::NotConnected
                   ? QStringLiteral("%1 is no longer connected. Start Play again, then Capture.").arg(mSelected.Label)
                   : QStringLiteral("The game's channel refused the request (status %1). Capture again.")
                         .arg(static_cast<uint32>(sent)));
        return false;
    }
    mIsHostedRequest = true;
    mIsStandaloneRequest = false;
    mDirectory = QDir(directory).absolutePath();
    mArmingLabel = mSelected.Label;
    mReport = {};
    mIdentity = {};
    mState = GraphicsCaptureControlState::Arming;
    mStatus = QStringLiteral("Asking %1 to capture its next frame...").arg(mArmingLabel);
    mHostedDeadline.start(
        static_cast<int>(rhi::DEFAULT_GRAPHICS_CAPTURE_DEADLINE_MILLISECONDS + HOSTED_REPORT_GRACE_MILLISECONDS));
    Q_EMIT Changed();
    return true;
}

void GraphicsCaptureController::updateHosted()
{
    // A game whose capture layer was off at launch is repaired for the next Play automatically.
    if (mHosted.HasCapability() == true && mHosted.GetCapability().Result == platform::HostedCaptureResult::Ok &&
        rhi::GetGraphicsCaptureError(mHosted.GetCapability().Error) == rhi::GraphicsCaptureError::RestartRequired &&
        rhi::GetGraphicsCaptureTool(mHosted.GetCapability().Tool) == rhi::GraphicsCaptureTool::Metal)
    {
        SetHostedCaptureLayerEnabled(true);
    }
    if (mIsHostedRequest == false || IsBusy() == false)
    {
        Q_EMIT Changed();
        return;
    }
    if (mHosted.IsActive() == false)
    {
        finishHosted();
        return;
    }
    if (mHosted.IsAnswered() == true)
    {
        mReport = MakeHostedReport(mHosted.GetReport(), mHosted.GetCaptureProducerIdentity());
        mState = GraphicsCaptureControlState::Active;
        switch (mReport.State)
        {
            case rhi::GraphicsCaptureState::Capturing:
                mStatus = QStringLiteral("Capturing frame %1 of %2...").arg(mReport.CapturedFrame).arg(mArmingLabel);
                break;
            case rhi::GraphicsCaptureState::Finalizing:
                mStatus = QStringLiteral("The game is writing the capture of frame %1...").arg(mReport.CapturedFrame);
                break;
            default:
                mStatus = QStringLiteral("Armed: %1 captures its next frame.").arg(mArmingLabel);
                break;
        }
    }
    Q_EMIT Changed();
}

void GraphicsCaptureController::finishHosted()
{
    mHostedDeadline.stop();
    const platform::HostedCaptureReport& hosted = mHosted.GetReport();
    const uint64 producer = mHosted.GetCaptureProducerIdentity();
    mReport = MakeHostedReport(hosted, producer);
    switch (mHosted.GetEnd())
    {
        case HostedCaptureEnd::ChannelEnded:
            finish(GraphicsCaptureControlState::Failed,
                   QStringLiteral("The game (process %1) stopped before its capture finished. Nothing was sent to "
                                  "another game, and the last drawable view is kept. Start Play again, then "
                                  "Capture.")
                       .arg(producer));
            return;
        case HostedCaptureEnd::Replaced:
            finish(GraphicsCaptureControlState::Failed,
                   QStringLiteral("Another game (process %1) replaced process %2 before its capture finished. The "
                                  "request was not redirected; select the new game, then Capture.")
                       .arg(mHosted.GetProducerIdentity())
                       .arg(producer));
            return;
        case HostedCaptureEnd::Abandoned:
            finish(GraphicsCaptureControlState::Failed,
                   QStringLiteral("%1 did not report its capture in time. The last drawable view is kept; "
                                  "Capture again.")
                       .arg(mArmingLabel));
            return;
        case HostedCaptureEnd::None:
        case HostedCaptureEnd::NotSent:
            finish(GraphicsCaptureControlState::Failed,
                   QStringLiteral("The capture request did not reach the game. Capture again."));
            return;
        case HostedCaptureEnd::Reported:
            break;
    }
    if (hosted.Result == platform::HostedCaptureResult::Unattached)
    {
        finish(GraphicsCaptureControlState::Failed,
               QStringLiteral("This game does not answer capture requests. Select Capture in Standalone Window "
                              "to capture the World standalone."));
        return;
    }
    if (hosted.Result == platform::HostedCaptureResult::UnknownCapture)
    {
        finish(GraphicsCaptureControlState::Failed,
               QStringLiteral("The game no longer knew the capture. Capture again."));
        return;
    }
    const QString artifactKept =
        mReport.IsArtifactPreserved == true
            ? QStringLiteral(" Partial artifact kept in %1").arg(QDir::toNativeSeparators(mDirectory))
            : QString();
    switch (mReport.State)
    {
        case rhi::GraphicsCaptureState::Complete: {
            QString manifest;
            const QString artifact = GetManifestArtifact(mDirectory, manifest);
            if (artifact.isEmpty() == true)
            {
                finish(GraphicsCaptureControlState::Failed,
                       QStringLiteral("The game reported a capture, but %1 holds no readable manifest. Capture "
                                      "again.")
                           .arg(QDir::toNativeSeparators(mDirectory)));
                return;
            }
            mLastResult =
            {
                .Directory = mDirectory,
                .Artifact = artifact,
                .Manifest = manifest,
                .TargetLabel = mArmingLabel,
                .CapturedFrame = mReport.CapturedFrame,
                .HostedSequence = mReport.HostedSequence,
            };
            finish(GraphicsCaptureControlState::Complete,
                   QStringLiteral("Captured game frame %1 of %2 (shown in the viewport as frame %3 of surface "
                                  "generation %4): %5")
                       .arg(mReport.CapturedFrame)
                       .arg(mArmingLabel)
                       .arg(mReport.HostedSequence)
                       .arg(mReport.HostedGeneration)
                       .arg(QDir::toNativeSeparators(artifact)));
            return;
        }
        case rhi::GraphicsCaptureState::Cancelled:
            finish(GraphicsCaptureControlState::Cancelled,
                   artifactKept.isEmpty() == true ? QStringLiteral("Capture cancelled; nothing was saved.")
                                                  : QStringLiteral("Capture cancelled.") + artifactKept);
            return;
        default:
            finish(GraphicsCaptureControlState::Failed,
                   describeHostedError(mReport.Error, mReport.Tool) + artifactKept);
            return;
    }
}

void GraphicsCaptureController::Poll()
{
    if (mIsHostedRequest == true || mIsStandaloneRequest == true)
    {
        // A hosted request advances with the game's reports (updateHosted).
        mTimer.stop();
        return;
    }
    if (mState == GraphicsCaptureControlState::Arming)
    {
        static_cast<void>(tryArm());
        Q_EMIT Changed();
        return;
    }
    if (mState != GraphicsCaptureControlState::Active)
    {
        mTimer.stop();
        return;
    }
    rhi::GraphicsCaptureReport report;
    if (rhi::GetGraphicsCaptureReport(mIdentity, report) != rhi::GraphicsCaptureError::None)
    {
        finish(GraphicsCaptureControlState::Failed,
               DescribeError(rhi::GraphicsCaptureError::StaleIdentity, mReport.Tool));
        return;
    }
    mReport = report;
    switch (report.State)
    {
        case rhi::GraphicsCaptureState::Idle:
        case rhi::GraphicsCaptureState::Armed:
            if (report.Target.Role == rhi::GraphicsCaptureTargetRole::EditorCompositor && mPreview.isNull() == false)
            {
                mPreview->RequestCompositorFrame();
            }
            mStatus = report.SkippedFrames == 0
                          ? QStringLiteral("Armed: capturing the next frame of %1.").arg(mArmingLabel)
                          : QStringLiteral("Armed: waiting for %1 to draw (%2 frames skipped).")
                                .arg(mArmingLabel)
                                .arg(report.SkippedFrames);
            break;
        case rhi::GraphicsCaptureState::Capturing:
            mStatus = QStringLiteral("Capturing frame %1 of %2...").arg(report.CapturedFrame).arg(mArmingLabel);
            break;
        case rhi::GraphicsCaptureState::Finalizing:
            mStatus = QStringLiteral("Writing the capture of frame %1...").arg(report.CapturedFrame);
            break;
        case rhi::GraphicsCaptureState::Complete: {
            const QDir directory(mDirectory);
            mLastResult =
            {
                .Directory = mDirectory,
                .Artifact = directory.filePath(GetText(report.Artifact.GetData())),
                .Manifest = directory.filePath(GetText(report.Manifest.GetData())),
                .TargetLabel = GetText(report.Target.Name.GetData()),
                .CapturedFrame = report.CapturedFrame,
            };
            finish(GraphicsCaptureControlState::Complete,
                   QStringLiteral("Captured frame %1 of %2 (requested after frame %3, %4 skipped): %5")
                       .arg(report.CapturedFrame)
                       .arg(mLastResult.TargetLabel)
                       .arg(report.RequestedFrame)
                       .arg(report.SkippedFrames)
                       .arg(QDir::toNativeSeparators(mLastResult.Artifact)));
            return;
        }
        case rhi::GraphicsCaptureState::Failed: {
            QString status = DescribeError(report.Error, report.Tool);
            if (report.Diagnostic[0] != '\0')
            {
                status += QStringLiteral(" Details: %1").arg(GetText(report.Diagnostic.GetData()));
            }
            if (report.IsArtifactPreserved == true)
            {
                status +=
                    QStringLiteral(" Partial artifact kept: %1")
                        .arg(QDir::toNativeSeparators(QDir(mDirectory).filePath(GetText(report.Artifact.GetData()))));
            }
            finish(GraphicsCaptureControlState::Failed, status);
            return;
        }
        case rhi::GraphicsCaptureState::Cancelled:
            finish(
                GraphicsCaptureControlState::Cancelled,
                report.IsArtifactPreserved == true
                    ? QStringLiteral("Capture cancelled. Partial artifact kept: %1")
                          .arg(QDir::toNativeSeparators(QDir(mDirectory).filePath(GetText(report.Artifact.GetData()))))
                    : QStringLiteral("Capture cancelled; nothing was saved."));
            return;
    }
    Q_EMIT Changed();
}

void GraphicsCaptureController::Cancel()
{
    if (mIsStandaloneRequest == true && IsBusy() == true)
    {
        // Stopping the standalone Play job ends the launch; EndStandaloneLaunch() then reports it.
        if (mIsStandaloneLaunched == true)
        {
            mIsStandaloneCancelRequested = true;
            mStatus = QStringLiteral("Stopping the standalone World...");
            Q_EMIT Changed();
            Q_EMIT StandaloneCaptureCancelRequested();
            return;
        }
        finish(GraphicsCaptureControlState::Cancelled, QStringLiteral("Capture cancelled; nothing was saved."));
        return;
    }
    if (mIsHostedRequest == true && IsBusy() == true)
    {
        if (mHosted.Cancel() == true)
        {
            mStatus = QStringLiteral("Cancelling the capture of %1...").arg(mArmingLabel);
            Q_EMIT Changed();
        }
        else if (mHosted.IsActive() == false)
        {
            finishHosted();
        }
        return;
    }
    if (mState == GraphicsCaptureControlState::Arming)
    {
        finish(GraphicsCaptureControlState::Cancelled, QStringLiteral("Capture cancelled; nothing was saved."));
        return;
    }
    if (mState != GraphicsCaptureControlState::Active)
    {
        return;
    }
    static_cast<void>(rhi::CancelGraphicsCapture(mIdentity));
    Poll();
}

void GraphicsCaptureController::finish(GraphicsCaptureControlState state, const QString& status)
{
    mTimer.stop();
    mHostedDeadline.stop();
    mStandaloneWatch.stop();
    mStandaloneStart.stop();
    mState = state;
    mStatus = status;
    // Remove a request directory that holds nothing, so cancelled and refused captures leave no clutter.
    if (state != GraphicsCaptureControlState::Complete && mDirectory.isEmpty() == false &&
        mReport.IsArtifactPreserved == false)
    {
        static_cast<void>(QDir().rmdir(mDirectory));
    }
    Q_EMIT Changed();
}

void GraphicsCaptureController::refuse(const QString& status)
{
    mState = GraphicsCaptureControlState::Failed;
    mStatus = status;
    Q_EMIT Changed();
}

GraphicsCaptureControlState GraphicsCaptureController::GetState() const noexcept
{
    return mState;
}

bool GraphicsCaptureController::IsBusy() const noexcept
{
    return mState == GraphicsCaptureControlState::Arming || mState == GraphicsCaptureControlState::Active;
}

QString GraphicsCaptureController::GetStatus() const
{
    return mStatus;
}

const rhi::GraphicsCaptureReport& GraphicsCaptureController::GetReport() const noexcept
{
    return mReport;
}

const GraphicsCaptureResult& GraphicsCaptureController::GetLastResult() const noexcept
{
    return mLastResult;
}

QString GraphicsCaptureController::GetLastDirectory() const
{
    return mDirectory;
}
} // namespace ludus::editor
