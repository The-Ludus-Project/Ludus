#include "internal/graphics_capture_controller.h"
#include "internal/render_preview.h"

#include <ludus/foundation/base/config.h>
#include <ludus/graphics/rhi/device.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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
} // namespace

GraphicsCaptureController::GraphicsCaptureController(RenderPreview* preview, QObject* parentOrNull)
    : QObject(parentOrNull), mPreview(preview)
{
    mTimer.setInterval(POLL_MILLISECONDS);
    connect(&mTimer, &QTimer::timeout, this, &GraphicsCaptureController::Poll);
    connectPreview();
}

GraphicsCaptureController::~GraphicsCaptureController()
{
    if (mState == GraphicsCaptureControlState::Active)
    {
        static_cast<void>(rhi::CancelGraphicsCapture(mIdentity));
    }
}

void GraphicsCaptureController::connectPreview()
{
    disconnect(mDeviceStopping);
    if (mPreview.isNull() == true)
    {
        return;
    }
    // A request still waiting for a frame boundary has not reached the RHI; the device it
    // was selected for is going away, so it ends here. An admitted request is ended by the
    // RHI (SessionEnded) and its terminal report stays readable.
    mDeviceStopping = connect(mPreview.data(), &RenderPreview::DeviceStopping, this, [this]() {
        if (mState == GraphicsCaptureControlState::Arming)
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

void GraphicsCaptureController::SetHostedProducer(uint64 producerIdentity, const QString& producerName)
{
    if (mHostedIdentity == producerIdentity && mHostedName == producerName)
    {
        return;
    }
    mHostedIdentity = producerIdentity;
    mHostedName = producerName;
    Q_EMIT Changed();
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
    GraphicsCaptureTargetOption option;
    option.Role = rhi::GraphicsCaptureTargetRole::EditorViewport;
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
    option.Capability =
        QStringLiteral("%1 · %2 · %3")
            .arg(backend, DescribeTool(capabilities.Tool))
            .arg(capabilities.CanCaptureFrame == true ? QStringLiteral("ready") : QStringLiteral("unavailable"));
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
    if (mHostedIdentity != 0)
    {
        GraphicsCaptureTargetOption hosted;
        hosted.Role = rhi::GraphicsCaptureTargetRole::HostedProducer;
        hosted.ProducerIdentity = mHostedIdentity;
        hosted.Label = mHostedName.isEmpty() == true
                           ? QStringLiteral("%1 (process %2)").arg(DescribeRole(hosted.Role)).arg(mHostedIdentity)
                           : QStringLiteral("%1: %2 (process %3)")
                                 .arg(DescribeRole(hosted.Role), mHostedName)
                                 .arg(mHostedIdentity);
        hosted.Capability = QStringLiteral("Captured in the game's own process");
        // The editor's capture of the shared image cannot show the game's draws, and the game's
        // own capture request does not cross the hosted-window channel yet.
        hosted.Reason = QStringLiteral("Capturing a game playing in the viewport is not available yet. Stop "
                                       "Play and run the game standalone with capture enabled (Metal: "
                                       "MTL_CAPTURE_ENABLED=1; Linux or Windows: launch it from RenderDoc).");
        targets.append(hosted);
    }
    return targets;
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
    const rhi::GraphicsCaptureError admitted = rhi::RequestGraphicsCapture(mPreview->GetDevice(), request, mIdentity);
    if (admitted != rhi::GraphicsCaptureError::None)
    {
        mReport.Error = admitted;
        finish(GraphicsCaptureControlState::Failed, DescribeError(admitted, capabilities.Tool));
        return false;
    }
    mState = GraphicsCaptureControlState::Active;
    mStatus = QStringLiteral("Armed: capturing the next frame of %1.").arg(mArmingLabel);
    return true;
}

void GraphicsCaptureController::Poll()
{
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
