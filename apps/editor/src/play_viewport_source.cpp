#include "internal/play_viewport_source.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/debug_text.hpp>

#include <string_view>

namespace ludus::editor
{
namespace
{
/// Capture sessions this editor process accepted; each game window gets the next one. GUI thread only.
foundation::uint64 gLastCaptureSession = 0;
namespace rhi = graphics::rhi;
namespace rr = graphics::renderer;
using foundation::float32;
using foundation::int32;
using foundation::uint32;
/// How often the source pumps the game's window channel, in milliseconds. The game waits for
/// the endpoint during window creation, and each pump returns released images to it.
constexpr int32 PUMP_INTERVAL_MILLISECONDS = 4;

QString DescribeRefusal(rhi::HostedConsumerRefusal refusal)
{
    switch (refusal)
    {
        case rhi::HostedConsumerRefusal::AdapterMismatch:
            return QStringLiteral("the game renders on another GPU adapter or driver");
        case rhi::HostedConsumerRefusal::UnsupportedHandle:
            return QStringLiteral("the game shares its images in a form this editor cannot import");
        case rhi::HostedConsumerRefusal::ImportFailed:
            return QStringLiteral("the game's images could not be imported");
        case rhi::HostedConsumerRefusal::ProtocolViolation:
            return QStringLiteral("the game announced a frame it did not share");
        case rhi::HostedConsumerRefusal::None:
            break;
    }
    return QStringLiteral("the game's images were refused");
}

bool IsSameContext(const rhi::NativeDeviceIdentity& first, const rhi::NativeDeviceIdentity& second) noexcept
{
    return first.Api == second.Api && first.Device.GetObject() == second.Device.GetObject() &&
           first.CommandQueue.GetObject() == second.CommandQueue.GetObject();
}
} // namespace

PlayViewportSource::PlayViewportSource(QObject* parentOrNull) : ViewportFrameSource(parentOrNull)
{
    mPumpTimer.setTimerType(Qt::PreciseTimer);
    mPumpTimer.setInterval(PUMP_INTERVAL_MILLISECONDS);
    connect(&mPumpTimer, &QTimer::timeout, this, &PlayViewportSource::Pump);
}

PlayViewportSource::~PlayViewportSource()
{
    Stop();
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): width, height and scale, in the order of the window extent.
bool PlayViewportSource::Start(const QString& parentDirectory,
                               const rhi::NativeDeviceIdentity& device,
                               uint32 width,
                               uint32 height,
                               float32 scale)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    if (mState != PlaySourceState::Stopped)
    {
        return false;
    }
    mUnavailableReason.clear();
    if (device.Api != rhi::Backend::Metal && device.Api != rhi::Backend::Vulkan &&
        device.Api != rhi::Backend::Direct3D12)
    {
        makeUnavailable(QStringLiteral("Play in the viewport needs a Metal, Vulkan or Direct3D 12 viewport device."));
        return false;
    }
    const QByteArray parent = parentDirectory.toUtf8();
    platform::HostedWindowEndpoint::StartInfo info;
    info.ParentDirectory = std::string_view(parent.constData(), static_cast<foundation::usize>(parent.size()));
    info.Width = width;
    info.Height = height;
    info.Scale = scale;
    // A Vulkan game prefers this device's adapter, so a multi-GPU host renders where the editor imports.
    platform::HostedAdapterIdentity adapter;
    if (rhi::TryGetHostedConsumerAdapter(device, adapter) == true)
    {
        info.ConsumerAdapterOrNull = &adapter;
    }
    const platform::HostedEndpointStatus started = mEndpoint.Start(info);
    if (started != platform::HostedEndpointStatus::Ok)
    {
        makeUnavailable(QStringLiteral("Play in the viewport could not open the game's window channel (status %1).")
                            .arg(static_cast<uint32>(started)));
        return false;
    }
    if (mConsumer.Start(mEndpoint, device) != rhi::HostedConsumerStatus::Ok)
    {
        mEndpoint.Stop();
        makeUnavailable(QStringLiteral("Play in the viewport cannot import game images on this GPU device."));
        return false;
    }
    mDevice = device;
    mTakenFrames = 0;
    setState(PlaySourceState::Listening);
    mPumpTimer.start();
    return true;
}

void PlayViewportSource::Stop() noexcept
{
    if (mState == PlaySourceState::Stopped)
    {
        return;
    }
    // A recording or capture keeps what the game sent before the channel closes.
    endHostedChannels();
    // A viewport ends its reads first; their markers are queued behind Qt's sampling.
    Q_EMIT ResettingFrames();
    for (HeldRead& held : mReads)
    {
        if (held.IsValid == true)
        {
            static_cast<void>(mConsumer.ReleaseFrameAfterQueue(held.Frame));
            held = {};
        }
    }
    mPumpTimer.stop();
    // Waits for queued markers before destroying the imports; closing the channel closes the game's window.
    mConsumer.Stop();
    mEndpoint.Stop();
    mDevice = {};
    setState(PlaySourceState::Stopped);
}

QString PlayViewportSource::GetChannelAddress() const
{
    const std::string_view address = mEndpoint.GetChannelAddress();
    return QString::fromUtf8(address.data(), static_cast<qsizetype>(address.size()));
}

void PlayViewportSource::Pump()
{
    if (mState == PlaySourceState::Stopped || mState == PlaySourceState::Unavailable)
    {
        return;
    }
    static_cast<void>(mEndpoint.Pump());
    const rhi::HostedConsumerStatus pumped = mConsumer.Pump();
    if (pumped == rhi::HostedConsumerStatus::Refused)
    {
        makeUnavailable(QStringLiteral("Play in the viewport is unavailable: ") +
                        DescribeRefusal(mConsumer.GetRefusal()) + QStringLiteral("."));
        return;
    }
    deliverRecordingEvents();
    deliverCaptureReports();
    foundation::logging::DebugUpdate update;
    while (mEndpoint.TryTakeDebugText(update) == true)
    {
        Q_EMIT DebugTextReceived(update);
    }
    const platform::HostedConnectionState connection = mEndpoint.GetState();
    if (connection == platform::HostedConnectionState::Disconnected && mState != PlaySourceState::Disconnected)
    {
        endHostedChannels();
        setState(PlaySourceState::Disconnected);
        return;
    }
    if (connection == platform::HostedConnectionState::Connected && mState == PlaySourceState::Listening)
    {
        // Every accepted game window is a new capture session, even for a reused process identifier.
        mCaptureSession = ++gLastCaptureSession;
        setState(PlaySourceState::Connected);
    }
    if (mConsumer.HasFrame() == true && mState != PlaySourceState::Disconnected)
    {
        if (mState == PlaySourceState::Connected)
        {
            setState(PlaySourceState::Playing);
        }
        Q_EMIT FrameReady();
    }
}

void PlayViewportSource::deliverRecordingEvents() noexcept
{
    platform::HostedRecordingEvent event;
    while (mRecordingSinkOrNull != nullptr && mEndpoint.TryTakeRecordingEvent(event) == true)
    {
        mRecordingSinkOrNull->AcceptRecordingEvent(event);
    }
}

void PlayViewportSource::endRecordingChannel() noexcept
{
    deliverRecordingEvents();
    HostedRecordingSink* sinkOrNull = mRecordingSinkOrNull;
    mRecordingSinkOrNull = nullptr;
    if (sinkOrNull != nullptr)
    {
        sinkOrNull->EndRecordingChannel();
    }
}

void PlayViewportSource::deliverCaptureReports() noexcept
{
    platform::HostedCaptureReport report;
    while (mCaptureSinkOrNull != nullptr && mEndpoint.TryTakeCaptureReport(report) == true)
    {
        mCaptureSinkOrNull->AcceptCaptureReport(report);
    }
}

void PlayViewportSource::endCaptureChannel() noexcept
{
    deliverCaptureReports();
    mCaptureSession = 0;
    HostedCaptureSink* sinkOrNull = mCaptureSinkOrNull;
    mCaptureSinkOrNull = nullptr;
    if (sinkOrNull != nullptr)
    {
        sinkOrNull->EndCaptureChannel();
    }
}

void PlayViewportSource::endHostedChannels() noexcept
{
    endRecordingChannel();
    endCaptureChannel();
}

bool PlayViewportSource::IsCaptureConnected() const noexcept
{
    return IsRecordingConnected();
}

platform::HostedEndpointStatus
PlayViewportSource::SendCaptureRequest(const platform::HostedCaptureRequest& request) noexcept
{
    return IsCaptureConnected() == true ? mEndpoint.SendCaptureRequest(request)
                                        : platform::HostedEndpointStatus::NotConnected;
}

foundation::uint64 PlayViewportSource::GetCaptureProducerIdentity() const noexcept
{
    return mEndpoint.GetPeerProcessId();
}

foundation::uint64 PlayViewportSource::GetCaptureSession() const noexcept
{
    return mCaptureSession;
}

void PlayViewportSource::SetCaptureSink(HostedCaptureSink* sinkOrNull) noexcept
{
    mCaptureSinkOrNull = sinkOrNull;
}

bool PlayViewportSource::IsRecordingConnected() const noexcept
{
    return (mState == PlaySourceState::Connected || mState == PlaySourceState::Playing) &&
           mEndpoint.GetState() == platform::HostedConnectionState::Connected;
}

platform::HostedEndpointStatus
PlayViewportSource::SendRecordingRequest(const platform::HostedRecordingRequest& request) noexcept
{
    return IsRecordingConnected() == true ? mEndpoint.SendRecordingRequest(request)
                                          : platform::HostedEndpointStatus::NotConnected;
}

foundation::uint64 PlayViewportSource::GetProducerProcessId() const noexcept
{
    return mEndpoint.GetPeerProcessId();
}

foundation::uint64 PlayViewportSource::GetConsumedFrames() const noexcept
{
    return mTakenFrames;
}

foundation::uint64 PlayViewportSource::GetDroppedRecordingEvents() const noexcept
{
    return mEndpoint.GetDroppedRecordingEvents();
}

void PlayViewportSource::SetRecordingSink(HostedRecordingSink* sinkOrNull) noexcept
{
    mRecordingSinkOrNull = sinkOrNull;
}

bool PlayViewportSource::HasPendingFrame() const noexcept
{
    return (mState == PlaySourceState::Connected || mState == PlaySourceState::Playing) && mConsumer.HasFrame();
}

bool PlayViewportSource::TakeFrame([[maybe_unused]] rr::ViewportFrame& outFrame,
                                   [[maybe_unused]] rr::ViewportImage& outImage) noexcept
{
    return false;
}

void PlayViewportSource::ReleaseFrame([[maybe_unused]] rr::ViewportFrame& inoutFrame) noexcept {}

void PlayViewportSource::Resize(int32 width, int32 height, float32 pixelRatio)
{
    if (width <= 0 || height <= 0 || mState == PlaySourceState::Stopped)
    {
        return;
    }
    // Before admission the endpoint records the extent and sends it in its Welcome.
    static_cast<void>(mEndpoint.SendResize(static_cast<uint32>(width), static_cast<uint32>(height), pixelRatio));
}

rhi::RasterStatus PlayViewportSource::TakeFrameRead(rhi::NativeDeviceLease device,
                                                    const rhi::NativeDeviceIdentity& consumer,
                                                    ViewportFrameRead& outRead) noexcept
{
    if (HasPendingFrame() == false)
    {
        return rhi::RasterStatus::NotReady;
    }
    if (IsSameContext(consumer, mDevice) == false)
    {
        return rhi::RasterStatus::InvalidState;
    }
    HeldRead* freeOrNull = nullptr;
    uint32 slot = 0;
    for (uint32 i = 0; i < MAX_FRAME_READS; ++i)
    {
        if (mReads[i].IsValid == false)
        {
            freeOrNull = &mReads[i];
            slot = i;
            break;
        }
    }
    if (freeOrNull == nullptr)
    {
        return rhi::RasterStatus::NotReady;
    }
    rhi::NativeDeviceInfo info;
    if (rhi::GetNativeDeviceInfo(device, info) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::InvalidHandle;
    }
    rhi::HostedFrame frame;
    const rhi::HostedConsumerStatus acquired = mConsumer.AcquireFrame(frame);
    if (acquired != rhi::HostedConsumerStatus::Ok)
    {
        return acquired == rhi::HostedConsumerStatus::Empty ? rhi::RasterStatus::NotReady : rhi::RasterStatus::Failed;
    }
    ViewportFrameRead read;
    read.Image.Device = info;
    read.Image.Revision = frame.Sequence;
    read.Image.ProducerOrdinal = frame.Sequence;
    read.Image.Format = rhi::RasterFormat::Rgba8Unorm;
    read.Image.Width = frame.Width;
    read.Image.Height = frame.Height;
    read.Image.MetalTexture = frame.MetalTexture;
    read.Image.VulkanImage = frame.VulkanImage;
    read.Image.VulkanLayout = frame.VulkanLayout;
    read.Image.Direct3D12Resource = frame.Direct3D12Resource;
    read.Image.IsDirect3D12ResourceInCommonState = frame.Direct3D12Resource.IsNull() == false;
    read.Image.SampledReadOnly = true;
    read.Token = mNextToken++;
    read.Slot = slot;
    *freeOrNull = { .IsValid = true, .Token = read.Token, .Frame = frame };
    ++mTakenFrames;
    outRead = foundation::Move(read);
    return rhi::RasterStatus::Ready;
}

void PlayViewportSource::PresentFrameRead(const ViewportFrameRead& read) noexcept
{
    const HeldRead* heldOrNull = findReadOrNull(read);
    if (heldOrNull != nullptr)
    {
        // InvalidState means the window went away and the consumer forgot the frame.
        static_cast<void>(mConsumer.PresentFrame(heldOrNull->Frame));
    }
}

rhi::RasterStatus PlayViewportSource::EndFrameRead(ViewportFrameRead& inoutRead) noexcept
{
    HeldRead* heldOrNull = findReadOrNull(inoutRead);
    if (heldOrNull == nullptr)
    {
        // Already reclaimed by Stop(): nothing is held any more.
        inoutRead = {};
        return rhi::RasterStatus::Ready;
    }
    const rhi::HostedConsumerStatus released = mConsumer.ReleaseFrameAfterQueue(heldOrNull->Frame);
    if (released == rhi::HostedConsumerStatus::Unavailable)
    {
        return rhi::RasterStatus::Unsupported;
    }
    // Ok queues the release behind Qt's submitted sampling; InvalidState means the consumer
    // already forgot the frame (its window went away). Either way the read is over.
    *heldOrNull = {};
    inoutRead = {};
    return rhi::RasterStatus::Ready;
}

void PlayViewportSource::DrainFrameRead(ViewportFrameRead& inoutRead) noexcept
{
    // The queued marker completes behind Qt's sampling; Stop() waits for it before destroying images.
    static_cast<void>(EndFrameRead(inoutRead));
    inoutRead = {};
}

void PlayViewportSource::setState(PlaySourceState state)
{
    if (state == mState)
    {
        return;
    }
    mState = state;
    Q_EMIT StateChanged();
}

void PlayViewportSource::makeUnavailable(const QString& reason)
{
    mUnavailableReason = reason;
    endHostedChannels();
    setState(PlaySourceState::Unavailable);
}

PlayViewportSource::HeldRead* PlayViewportSource::findReadOrNull(const ViewportFrameRead& read) noexcept
{
    if (read.Slot >= MAX_FRAME_READS || read.Token == 0)
    {
        return nullptr;
    }
    HeldRead& held = mReads[read.Slot];
    return held.IsValid == true && held.Token == read.Token ? &held : nullptr;
}
} // namespace ludus::editor
