#include "internal/window_hosted.hpp"

#include <ludus/foundation/logging/debug_text.hpp>

#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
#    include "internal/hosted_mach.hpp"
#elif LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
#    include "internal/hosted_pipe.hpp"
#endif

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/input/keyboard_event.h>
#include <ludus/platform/hosted_capture.h>
#include <ludus/platform/hosted_surface.h>
#include <ludus/platform/keyboard_sink.h>
#include <ludus/platform/log_categories.h>
#include <ludus/platform/native_window.h>

#include <cstdlib>
#include <cstring>
#include <new>
#if LUDUS_TARGET_OS != LUDUS_OS_WINDOWS
#    include <sys/socket.h>
#    include <sys/un.h>
#endif

// The hosted window reproduces the Cocoa and Wayland event vocabulary from a
// host channel; see docs/architecture/editor-gui-systems.md, "The hosted window".
namespace ludus::platform::hosted
{
namespace
{
/// Receive-and-decode rounds per HandleEvent(), bounding one pump to 64 KiB.
constexpr usize MAX_RECEIVE_ROUNDS = 16;
constexpr foundation::uint64 NANOSECONDS_PER_MILLISECOND = 1'000'000;

/// A frame announced to the endpoint and not yet released.
struct AnnouncedFrame final
{
    uint32 Generation = 0;
    uint32 Image = 0;
    /// Zero for a free entry; announced sequences are nonzero.
    foundation::uint64 Sequence = 0;
    bool IsPresented = false;
    /// Announced while the window tracked frames, so its later notices are reported.
    bool IsTracked = false;
};

class WindowHosted final : public WindowBase,
                           public HostedSurfaceChannel,
                           public HostedRecordingChannel,
                           public HostedCaptureChannel
{
public:
    WindowHosted(const CreateInfo& info, SocketDescriptor&& connection, const Token& token) noexcept
        : WindowBase(info), mConnection(foundation::Move(connection)),
          mShouldReceiveRelativePointer(LUDUS_TARGET_OS == LUDUS_OS_MACOS &&
                                        info.ShouldReceiveHostedRelativePointer == true),
          mToken(token)
    {
        mNativeWindowInfo.System = WindowSystem::Hosted;
        mNativeWindowInfo.HostedSurfaceOrNull = this;
        mNativeWindowInfo.HostedRecordingOrNull = this;
        mNativeWindowInfo.HostedCaptureOrNull = this;
        const char* captureRootOrNull = ::getenv(HOSTED_CAPTURE_DIRECTORY_ENVIRONMENT_VARIABLE);
        if (captureRootOrNull != nullptr &&
            mCaptureRoot.TryAssign(std::string_view(captureRootOrNull)) != foundation::StringStatus::Ok)
        {
            mCaptureRoot = {};
            LUDUS_LOG_WARN(LOG_PLATFORM,
                           "{} is longer than {} bytes; the editor cannot capture this game",
                           HOSTED_CAPTURE_DIRECTORY_ENVIRONMENT_VARIABLE,
                           HOSTED_CAPTURE_ROOT_BYTES);
        }
    }
    ~WindowHosted() noexcept override
    {
        closeWindow();
    }
    WindowHosted(const WindowHosted&) = delete;
    WindowHosted& operator=(const WindowHosted&) = delete;
    WindowHosted(WindowHosted&&) = delete;
    WindowHosted& operator=(WindowHosted&&) = delete;

    bool HandleEvent([[maybe_unused]] const Event& event) noexcept override
    {
        if (mIsClosed == true)
        {
            return false;
        }
        synchronizeSink();
        bool isChannelLost = mIsChannelLost == true || flushSend() == false || processBuffered() == false;
        for (usize round = 0; round < MAX_RECEIVE_ROUNDS && isChannelLost == false && mIsClosed == false; ++round)
        {
            usize received = 0;
            const TransferStatus status =
                ReceiveSome(mConnection.Get(),
                            {mReceived.GetData() + mReceivedSize, mReceived.GetSize() - mReceivedSize},
                            received);
            if (status == TransferStatus::WouldBlock)
            {
                break;
            }
            if (status != TransferStatus::Progress)
            {
                isChannelLost = true;
                break;
            }
            mReceivedSize += received;
            isChannelLost = processBuffered() == false;
        }
        if (isChannelLost == false && mIsClosed == false)
        {
            isChannelLost = answerUnattachedRequests() == false || answerUnattachedCaptureRequests() == false;
        }
        if (isChannelLost == true)
        {
            // Losing the channel is a close, exactly as closing a native window would be.
            closeWindow();
        }
        return mIsClosed == false;
    }

    /// Wait for the endpoint's answer to the Hello.
    [[nodiscard]] bool WaitForWelcome(uint32 timeoutMilliseconds, HostedRefusal& outRefusal) noexcept
    {
        const foundation::time::Timestamp start = foundation::time::Now();
        while (true)
        {
            Message message;
            usize consumed = 0;
            const DecodeStatus decoded = TryDecodeMessage({mReceived.GetData(), mReceivedSize}, message, consumed);
            if (decoded == DecodeStatus::Malformed)
            {
                return false;
            }
            if (decoded == DecodeStatus::Ok)
            {
                if (message.Kind == MessageKind::Refused)
                {
                    outRefusal = message.Refusal;
                    return false;
                }
                if (message.Kind != MessageKind::Welcome)
                {
                    return false;
                }
                consume(consumed);
                mHostWidth = message.Width;
                mHostHeight = message.Height;
                mNativeWindowInfo.Scale = message.Scale;
                mVisibility = message.Visibility;
                mNonce = message.Nonce;
                mHasConsumerAdapter = message.HasConsumerAdapter;
                mConsumerAdapter = { .DeviceUuid = message.DeviceUuid, .DriverUuid = message.DriverUuid };
                publishExtent();
                return true;
            }
            const foundation::uint64 limit =
                static_cast<foundation::uint64>(timeoutMilliseconds) * NANOSECONDS_PER_MILLISECOND;
            const foundation::uint64 elapsed = foundation::time::Now().Nanoseconds - start.Nanoseconds;
            if (elapsed >= limit || WaitUntilReadable(mConnection.Get(), {limit - elapsed}) == false)
            {
                return false;
            }
            usize received = 0;
            const TransferStatus status =
                ReceiveSome(mConnection.Get(),
                            {mReceived.GetData() + mReceivedSize, mReceived.GetSize() - mReceivedSize},
                            received);
            if (status == TransferStatus::Closed || status == TransferStatus::Failed)
            {
                return false;
            }
            if (status == TransferStatus::Progress)
            {
                mReceivedSize += received;
            }
        }
    }

private:
    /// Decode and apply every complete buffered message; false on a protocol violation.
    [[nodiscard]] bool processBuffered() noexcept
    {
        while (mIsClosed == false)
        {
            Message message;
            usize consumed = 0;
            const DecodeStatus decoded = TryDecodeMessage({mReceived.GetData(), mReceivedSize}, message, consumed);
            if (decoded == DecodeStatus::NeedMore)
            {
                return true;
            }
            if (decoded == DecodeStatus::Malformed)
            {
                return false;
            }
            consume(consumed);
            if (apply(message) == false)
            {
                return false;
            }
        }
        return true;
    }

    void consume(usize size) noexcept
    {
        std::memmove(mReceived.GetData(), mReceived.GetData() + size, mReceivedSize - size);
        mReceivedSize -= size;
    }

    [[nodiscard]] bool apply(const Message& message) noexcept
    {
        switch (message.Kind)
        {
            case MessageKind::Resize:
                mHostWidth = message.Width;
                mHostHeight = message.Height;
                mNativeWindowInfo.Scale = message.Scale;
                publishExtent();
                return true;
            case MessageKind::Visibility:
                mVisibility = message.Visibility;
                publishExtent();
                return true;
            case MessageKind::Reset:
                applyReset(message.Reason, message.Baseline);
                return true;
            case MessageKind::Key:
                applyKey(message);
                return true;
            case MessageKind::RelativePointerMotion:
                if (mShouldReceiveRelativePointer == false)
                {
                    return false;
                }
                if (mIsFocused == true)
                {
                    mRelativePointerMotion.Horizontal += message.PointerMotion.Horizontal;
                    mRelativePointerMotion.Vertical += message.PointerMotion.Vertical;
                }
                return true;
            case MessageKind::Close:
                closeWindow();
                return true;
            case MessageKind::Release:
                return queueRelease(message);
            case MessageKind::Presented:
                return queuePresented(message);
            case MessageKind::ImagesCopied:
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
                return acceptCopiedImages(message.Generation);
#else
                return false;
#endif
            case MessageKind::RecordingRequest:
                return queueRecordingRequest(message.RecordingRequest);
            case MessageKind::CaptureRequest:
                return queueCaptureRequest(message.CaptureRequest);
            case MessageKind::Hello:
            case MessageKind::Welcome:
            case MessageKind::Refused:
            case MessageKind::Images:
            case MessageKind::Present:
            case MessageKind::RecordingAcknowledgement:
            case MessageKind::RecordingSample:
            case MessageKind::DebugText:
            case MessageKind::CaptureReport:
                break;
        }
        // Handshake messages after the handshake, and window-to-endpoint messages,
        // violate the protocol.
        return false;
    }

    [[nodiscard]] bool queueRecordingRequest(const HostedRecordingRequest& request) noexcept
    {
        // A conforming endpoint keeps at most MAX_HOSTED_RECORDING_REQUESTS unanswered.
        if (mRequestCount == MAX_HOSTED_RECORDING_REQUESTS)
        {
            return false;
        }
        mRequests[(mRequestFirst + mRequestCount) % MAX_HOSTED_RECORDING_REQUESTS] = request;
        ++mRequestCount;
        return true;
    }

    /// @brief Answer queued requests while no recorder is attached.
    ///
    /// A Start is Unsupported and a Stop names no running recording. Requests that do not
    /// fit the recording send room stay queued for the next HandleEvent().
    /// @return false when the channel is lost.
    [[nodiscard]] bool answerUnattachedRequests() noexcept
    {
        while (mIsRecorderAttached == false && mRequestCount > 0)
        {
            const HostedRecordingRequest& request = mRequests[mRequestFirst];
            HostedRecordingAcknowledgement acknowledgement;
            acknowledgement.Kind = request.Kind;
            acknowledgement.Result = request.Kind == HostedRecordingRequestKind::Start
                                         ? HostedRecordingResult::Unsupported
                                         : HostedRecordingResult::UnknownRecording;
            acknowledgement.Recording = request.Recording;
            acknowledgement.Request = request.Request;
            acknowledgement.Ticks = foundation::time::NowTicks();
            const HostedSurfaceStatus status = Acknowledge(acknowledgement);
            if (status == HostedSurfaceStatus::Busy)
            {
                return true;
            }
            if (status == HostedSurfaceStatus::Disconnected)
            {
                return false;
            }
            mRequestFirst = (mRequestFirst + 1) % MAX_HOSTED_RECORDING_REQUESTS;
            --mRequestCount;
        }
        return true;
    }

    [[nodiscard]] bool queueCaptureRequest(const HostedCaptureRequest& request) noexcept
    {
        // A conforming endpoint keeps at most MAX_HOSTED_CAPTURE_REQUESTS unanswered.
        if (mCaptureRequestCount == MAX_HOSTED_CAPTURE_REQUESTS)
        {
            return false;
        }
        mCaptureRequests[(mCaptureRequestFirst + mCaptureRequestCount) % MAX_HOSTED_CAPTURE_REQUESTS] = request;
        ++mCaptureRequestCount;
        return true;
    }

    /// @brief Answer queued capture requests while no capture bridge is attached.
    ///
    /// A Query or Capture is Unattached and a Cancel names no running capture. Requests that
    /// do not fit the capture send room stay queued for the next HandleEvent().
    /// @return false when the channel is lost.
    [[nodiscard]] bool answerUnattachedCaptureRequests() noexcept
    {
        while (mIsCapturerAttached == false && mCaptureRequestCount > 0)
        {
            const HostedCaptureRequest& request = mCaptureRequests[mCaptureRequestFirst];
            HostedCaptureReport report;
            report.Kind = request.Kind;
            report.Result = request.Kind == HostedCaptureRequestKind::Cancel ? HostedCaptureResult::UnknownCapture
                                                                             : HostedCaptureResult::Unattached;
            report.Capture = request.Capture;
            report.Request = request.Request;
            const HostedSurfaceStatus status = SendCaptureReport(report);
            if (status == HostedSurfaceStatus::Busy)
            {
                return true;
            }
            if (status == HostedSurfaceStatus::Disconnected)
            {
                return false;
            }
            mCaptureRequestFirst = (mCaptureRequestFirst + 1) % MAX_HOSTED_CAPTURE_REQUESTS;
            --mCaptureRequestCount;
        }
        return true;
    }

    /// @brief Queue one recording message without taking the surface send room.
    [[nodiscard]] HostedSurfaceStatus sendRecording(const Message& message) noexcept
    {
        if (isSurfaceUsable() == false || flushSend() == false)
        {
            return HostedSurfaceStatus::Disconnected;
        }
        foundation::StaticArray<uint8, MAX_MESSAGE_BYTES> encoded{};
        usize size = 0;
        if (TryEncodeMessage(message, {encoded.GetData(), encoded.GetSize()}, size) == false)
        {
            return HostedSurfaceStatus::InvalidArgument;
        }
        if (mSendSize + size + SURFACE_SEND_RESERVE_BYTES > mSend.GetSize())
        {
            return HostedSurfaceStatus::Busy;
        }
        std::memcpy(mSend.GetData() + mSendSize, encoded.GetData(), size);
        mSendSize += size;
        return flushSend() == true ? HostedSurfaceStatus::Ok : HostedSurfaceStatus::Disconnected;
    }

    [[nodiscard]] bool queueRelease(const Message& message) noexcept
    {
        // The endpoint releases only frames this window announced.
        if (mHasPresented == false || message.Generation > mLastGeneration || message.Sequence > mLastSequence)
        {
            return false;
        }
        AnnouncedFrame* frameOrNull = findAnnouncedOrNull(message.Generation, message.Image);
        const bool isCurrentUse = frameOrNull != nullptr && frameOrNull->Sequence == message.Sequence;
        // A duplicate or late release names a use of the image that already ended, and returning
        // the image again would free a later frame drawn into it: it is ignored. Only a window
        // whose table lost an announcement still returns such an image, as it cannot tell.
        if (isCurrentUse == false && mIsAnnouncementLost == false)
        {
            return true;
        }
        // A conforming endpoint releases at most the images it was shown.
        if (mReleaseCount == MAX_QUEUED_RELEASES)
        {
            return false;
        }
        mReleases[(mReleaseFirst + mReleaseCount) % MAX_QUEUED_RELEASES] =
        {
            .Generation = message.Generation,
            .Image = message.Image,
        };
        ++mReleaseCount;
        if (isCurrentUse == true)
        {
            if (frameOrNull->IsTracked == true)
            {
                pushFrameNotice(HostedFrameNoticeKind::Released, *frameOrNull);
            }
            *frameOrNull = {};
        }
        return true;
    }

    /// Record the consumer's compositor submission of an announced frame.
    [[nodiscard]] bool queuePresented(const Message& message) noexcept
    {
        // The endpoint reports only frames this window announced.
        if (mHasPresented == false || message.Generation > mLastGeneration || message.Sequence > mLastSequence)
        {
            return false;
        }
        if (mIsTrackingFrames == false)
        {
            return true;
        }
        AnnouncedFrame* frameOrNull = findAnnouncedOrNull(message.Generation, message.Image);
        // A Presented for a frame already released or presented, or for an older use of the
        // image, cannot describe the frame the producer tracks: it is ignored.
        if (frameOrNull != nullptr && frameOrNull->Sequence == message.Sequence && frameOrNull->IsPresented == false &&
            frameOrNull->IsTracked == true)
        {
            frameOrNull->IsPresented = true;
            pushFrameNotice(HostedFrameNoticeKind::Presented, *frameOrNull);
        }
        return true;
    }

    [[nodiscard]] AnnouncedFrame* findAnnouncedOrNull(uint32 generation, uint32 image) noexcept
    {
        for (AnnouncedFrame& frame : mAnnounced)
        {
            if (frame.Sequence != 0 && frame.Generation == generation && frame.Image == image)
            {
                return &frame;
            }
        }
        return nullptr;
    }

    void pushFrameNotice(HostedFrameNoticeKind kind, const AnnouncedFrame& frame) noexcept
    {
        if (mIsTrackingFrames == false || mAreFrameNoticesLost == true)
        {
            return;
        }
        if (mFrameNoticeCount == MAX_HOSTED_FRAME_NOTICES)
        {
            mAreFrameNoticesLost = true;
            return;
        }
        mFrameNotices[(mFrameNoticeFirst + mFrameNoticeCount) % MAX_HOSTED_FRAME_NOTICES] =
        {
            .Kind = kind,
            .Generation = frame.Generation,
            .Image = frame.Image,
            .Sequence = frame.Sequence,
        };
        ++mFrameNoticeCount;
    }

    /// Remember an announced frame until its Release, which must name the same sequence.
    void recordAnnounced(uint32 generation, uint32 image, foundation::uint64 sequence) noexcept
    {
        // An image is announced again only after its Release.
        AnnouncedFrame* slotOrNull = findAnnouncedOrNull(generation, image);
        for (usize i = 0; slotOrNull == nullptr && i < mAnnounced.GetSize(); ++i)
        {
            slotOrNull = mAnnounced[i].Sequence == 0 ? &mAnnounced[i] : nullptr;
        }
        const AnnouncedFrame frame
        {
            .Generation = generation,
            .Image = image,
            .Sequence = sequence,
            .IsTracked = mIsTrackingFrames,
        };
        if (slotOrNull == nullptr)
        {
            // More images held than a producer ring can have: the table can no longer be exact.
            mIsAnnouncementLost = true;
            mAreFrameNoticesLost = true;
            return;
        }
        *slotOrNull = frame;
        pushFrameNotice(HostedFrameNoticeKind::Announced, frame);
    }

    /// @brief Receive what the socket holds and move every Release out of the buffer.
    ///
    /// Window events stay buffered, in order, for HandleEvent(). Channel loss or a
    /// malformed stream is recorded; HandleEvent() then reports the close.
    void receiveReleases() noexcept
    {
        for (usize round = 0; round < MAX_RECEIVE_ROUNDS && mIsChannelLost == false; ++round)
        {
            if (extractReleases() == false)
            {
                mIsChannelLost = true;
                return;
            }
            if (mReceivedSize == mReceived.GetSize())
            {
                // Window events fill the buffer; HandleEvent() must drain them first.
                return;
            }
            usize received = 0;
            const TransferStatus status =
                ReceiveSome(mConnection.Get(),
                            {mReceived.GetData() + mReceivedSize, mReceived.GetSize() - mReceivedSize},
                            received);
            if (status == TransferStatus::WouldBlock)
            {
                return;
            }
            if (status != TransferStatus::Progress)
            {
                mIsChannelLost = true;
                return;
            }
            mReceivedSize += received;
        }
        if (mIsChannelLost == false && extractReleases() == false)
        {
            mIsChannelLost = true;
        }
    }

    [[nodiscard]] bool extractReleases() noexcept
    {
        usize offset = 0;
        while (offset < mReceivedSize && mReleaseCount < MAX_QUEUED_RELEASES)
        {
            Message message;
            usize consumed = 0;
            const DecodeStatus decoded =
                TryDecodeMessage({mReceived.GetData() + offset, mReceivedSize - offset}, message, consumed);
            if (decoded == DecodeStatus::NeedMore)
            {
                return true;
            }
            if (decoded == DecodeStatus::Malformed)
            {
                return false;
            }
            if (message.Kind != MessageKind::Release && message.Kind != MessageKind::Presented)
            {
                offset += consumed;
                continue;
            }
            const bool isQueued =
                message.Kind == MessageKind::Release ? queueRelease(message) : queuePresented(message);
            if (isQueued == false)
            {
                return false;
            }
            std::memmove(mReceived.GetData() + offset,
                         mReceived.GetData() + offset + consumed,
                         mReceivedSize - offset - consumed);
            mReceivedSize -= consumed;
        }
        return true;
    }

    /// Send queued bytes; false when the channel is lost.
    [[nodiscard]] bool flushSend() noexcept
    {
        while (mSendSize > 0)
        {
            usize sent = 0;
            const TransferStatus status = SendSome(mConnection.Get(), {mSend.GetData(), mSendSize}, sent);
            if (status == TransferStatus::WouldBlock)
            {
                return true;
            }
            if (status != TransferStatus::Progress)
            {
                mIsChannelLost = true;
                return false;
            }
            std::memmove(mSend.GetData(), mSend.GetData() + sent, mSendSize - sent);
            mSendSize -= sent;
        }
        return true;
    }

    [[nodiscard]] bool enqueueSend(const Message& message) noexcept
    {
        usize size = 0;
        if (TryEncodeMessage(message, {mSend.GetData() + mSendSize, mSend.GetSize() - mSendSize}, size) == false)
        {
            return false;
        }
        mSendSize += size;
        return true;
    }

    [[nodiscard]] bool isSurfaceUsable() const noexcept
    {
        return mIsClosed == false && mIsChannelLost == false;
    }

    [[nodiscard]] static bool isValidImages(const HostedSurfaceImages& images) noexcept
    {
        Message message = makeImagesMessage(images);
        for (const HostedImageHandle& handle : images.Handles)
        {
            if (handle.GetKind() != message.HandleKind)
            {
                return false;
            }
        }
        return IsValidImagesMessage(message);
    }

    [[nodiscard]] static Message makeImagesMessage(const HostedSurfaceImages& images) noexcept
    {
        Message message;
        message.Kind = MessageKind::Images;
        message.Generation = images.Generation;
        message.Width = images.Width;
        message.Height = images.Height;
        message.Format = images.Format;
        message.HandleKind = images.Handles[0].GetKind();
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
        for (usize i = 0; i < HOSTED_SURFACE_IMAGE_COUNT; ++i)
        {
            message.Win32HandleValues[i] = reinterpret_cast<usize>(images.Handles[i].GetWin32Handle());
        }
#endif
        message.AllocationSizes = images.AllocationSizes;
        message.MemoryTypeIndex = images.MemoryTypeIndex;
        message.DeviceUuid = images.DeviceUuid;
        message.DriverUuid = images.DriverUuid;
        return message;
    }

#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    [[nodiscard]] HostedSurfaceStatus publishWin32Handles(HostedSurfaceImages& inoutImages) noexcept
    {
        for (HostedSurfaceImages& retained : mPendingCopies)
        {
            if (retained.Generation == 0)
            {
                if (enqueueSend(makeImagesMessage(inoutImages)) == false)
                {
                    return HostedSurfaceStatus::Busy;
                }
                retained.Generation = inoutImages.Generation;
                retained.Handles = foundation::Move(inoutImages.Handles);
                // Ownership transferred when queued. A subsequent pipe error is
                // reported by the next operation and closes all pending copies.
                static_cast<void>(flushSend());
                return HostedSurfaceStatus::Ok;
            }
        }
        return HostedSurfaceStatus::Busy;
    }

    [[nodiscard]] bool acceptCopiedImages(uint32 generation) noexcept
    {
        for (HostedSurfaceImages& retained : mPendingCopies)
        {
            if (retained.Generation == generation)
            {
                retained = {};
                return true;
            }
        }
        return false;
    }
#else
    [[nodiscard]] HostedSurfaceStatus publishDescriptors(HostedSurfaceImages& inoutImages) noexcept
    {
        // The descriptors ride on the message's first byte, so the queue must be empty.
        if (mSendSize > 0)
        {
            return HostedSurfaceStatus::Busy;
        }
        foundation::StaticArray<uint8, MAX_MESSAGE_BYTES> bytes{};
        usize size = 0;
        if (TryEncodeMessage(makeImagesMessage(inoutImages), {bytes.GetData(), bytes.GetSize()}, size) == false)
        {
            return HostedSurfaceStatus::InvalidArgument;
        }
        foundation::StaticArray<int32, HOSTED_SURFACE_IMAGE_COUNT> descriptors{};
        for (usize i = 0; i < HOSTED_SURFACE_IMAGE_COUNT; ++i)
        {
            descriptors[i] = inoutImages.Handles[i].GetFileDescriptor();
        }
        usize sent = 0;
        const TransferStatus status = SendWithDescriptors(mConnection.Get(),
                                                          {bytes.GetData(), size},
                                                          descriptors.GetData(),
                                                          descriptors.GetSize(),
                                                          sent);
        if (status == TransferStatus::WouldBlock)
        {
            return HostedSurfaceStatus::Busy;
        }
        if (status != TransferStatus::Progress)
        {
            mIsChannelLost = true;
            return HostedSurfaceStatus::Disconnected;
        }
        // The kernel duplicated the descriptors into the message; the rest of a short
        // write follows without them.
        std::memcpy(mSend.GetData(), bytes.GetData() + sent, size - sent);
        mSendSize = size - sent;
        for (HostedImageHandle& handle : inoutImages.Handles)
        {
            handle.Reset();
        }
        return HostedSurfaceStatus::Ok;
    }

#endif

#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    [[nodiscard]] HostedSurfaceStatus publishMachPorts(HostedSurfaceImages& inoutImages) noexcept
    {
        if (mRendezvous.IsConnected() == false)
        {
            RendezvousName name;
            if (TryFormatRendezvousName(mNonce, name) == false)
            {
                return HostedSurfaceStatus::Unavailable;
            }
            if (mRendezvous.TryConnect(name) == false)
            {
                mIsChannelLost = true;
                return HostedSurfaceStatus::Disconnected;
            }
        }
        // Reserve the socket message first, so a sent Mach message is always announced.
        if (mSend.GetSize() - mSendSize < MAX_MESSAGE_BYTES)
        {
            return HostedSurfaceStatus::Busy;
        }
        const RendezvousSendStatus status = mRendezvous.TrySend(mToken, inoutImages.Generation, inoutImages.Handles);
        if (status == RendezvousSendStatus::Busy)
        {
            return HostedSurfaceStatus::Busy;
        }
        if (status != RendezvousSendStatus::Ok || enqueueSend(makeImagesMessage(inoutImages)) == false)
        {
            mIsChannelLost = true;
            return HostedSurfaceStatus::Disconnected;
        }
        // The message carried copies; this window's own rights are no longer needed.
        for (HostedImageHandle& handle : inoutImages.Handles)
        {
            handle.Reset();
        }
        return flushSend() == true ? HostedSurfaceStatus::Ok : HostedSurfaceStatus::Disconnected;
    }
#endif

public:
    HostedSurfaceStatus PublishImages(HostedSurfaceImages& inoutImages) noexcept override
    {
        if (isSurfaceUsable() == false || flushSend() == false)
        {
            return HostedSurfaceStatus::Disconnected;
        }
        if (isValidImages(inoutImages) == false || inoutImages.Generation <= mLastGeneration)
        {
            return HostedSurfaceStatus::InvalidArgument;
        }
        HostedSurfaceStatus status = HostedSurfaceStatus::Unavailable;
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
        if (inoutImages.Handles[0].GetKind() == HostedHandleKind::Win32SharedResource)
        {
            status = publishWin32Handles(inoutImages);
        }
#else
        if (inoutImages.Handles[0].GetKind() == HostedHandleKind::OpaqueFileDescriptor)
        {
            status = publishDescriptors(inoutImages);
        }
#endif
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        if (inoutImages.Handles[0].GetKind() == HostedHandleKind::MachPort)
        {
            status = publishMachPorts(inoutImages);
        }
#endif
        if (status == HostedSurfaceStatus::Ok)
        {
            mLastGeneration = inoutImages.Generation;
        }
        return status;
    }

    HostedSurfaceStatus Present(uint32 generation, uint32 image, foundation::uint64 sequence) noexcept override
    {
        if (isSurfaceUsable() == false || flushSend() == false)
        {
            return HostedSurfaceStatus::Disconnected;
        }
        if (generation == 0 || generation > mLastGeneration || image >= HOSTED_SURFACE_IMAGE_COUNT ||
            (mHasPresented == true && sequence <= mLastSequence))
        {
            return HostedSurfaceStatus::InvalidArgument;
        }
        Message message;
        message.Kind = MessageKind::Present;
        message.Generation = generation;
        message.Image = image;
        message.Sequence = sequence;
        if (enqueueSend(message) == false)
        {
            return HostedSurfaceStatus::Busy;
        }
        mHasPresented = true;
        mLastSequence = sequence;
        if (flushSend() == false)
        {
            return HostedSurfaceStatus::Disconnected;
        }
        recordAnnounced(generation, image, sequence);
        return HostedSurfaceStatus::Ok;
    }

    bool TrackFrames() noexcept override
    {
        mIsTrackingFrames = true;
        return true;
    }

    void DiscardFrame(uint32 generation, uint32 image, foundation::uint64 sequence) noexcept override
    {
        pushFrameNotice(HostedFrameNoticeKind::Discarded,
                        { .Generation = generation, .Image = image, .Sequence = sequence });
    }

    HostedSurfaceStatus TakeFrameNotice(HostedFrameNotice& outNotice) noexcept override
    {
        if (mIsTrackingFrames == false || mAreFrameNoticesLost == true)
        {
            return HostedSurfaceStatus::Unavailable;
        }
        if (mFrameNoticeCount == 0 && isSurfaceUsable() == true)
        {
            receiveReleases();
        }
        if (mAreFrameNoticesLost == true)
        {
            return HostedSurfaceStatus::Unavailable;
        }
        if (mFrameNoticeCount > 0)
        {
            outNotice = mFrameNotices[mFrameNoticeFirst];
            mFrameNoticeFirst = (mFrameNoticeFirst + 1) % MAX_HOSTED_FRAME_NOTICES;
            --mFrameNoticeCount;
            return HostedSurfaceStatus::Ok;
        }
        return isSurfaceUsable() == true ? HostedSurfaceStatus::Busy : HostedSurfaceStatus::Disconnected;
    }

    HostedSurfaceStatus TakeRelease(HostedImageRelease& outRelease) noexcept override
    {
        if (mReleaseCount == 0 && isSurfaceUsable() == true)
        {
            receiveReleases();
        }
        if (mReleaseCount > 0)
        {
            outRelease = mReleases[mReleaseFirst];
            mReleaseFirst = (mReleaseFirst + 1) % MAX_QUEUED_RELEASES;
            --mReleaseCount;
            return HostedSurfaceStatus::Ok;
        }
        return isSurfaceUsable() == true ? HostedSurfaceStatus::Busy : HostedSurfaceStatus::Disconnected;
    }

    bool TryGetConsumerAdapter(HostedAdapterIdentity& outAdapter) const noexcept override
    {
        if (mHasConsumerAdapter == false)
        {
            return false;
        }
        outAdapter = mConsumerAdapter;
        return true;
    }

    void AttachRecorder() noexcept override
    {
        mIsRecorderAttached = true;
    }

    void DetachRecorder() noexcept override
    {
        mIsRecorderAttached = false;
    }

    bool TryTakeRecordingRequest(HostedRecordingRequest& outRequest) noexcept override
    {
        if (mIsRecorderAttached == false || mRequestCount == 0)
        {
            return false;
        }
        outRequest = mRequests[mRequestFirst];
        mRequestFirst = (mRequestFirst + 1) % MAX_HOSTED_RECORDING_REQUESTS;
        --mRequestCount;
        return true;
    }

    HostedSurfaceStatus Acknowledge(const HostedRecordingAcknowledgement& acknowledgement) noexcept override
    {
        if (IsValidRecordingAcknowledgement(acknowledgement) == false)
        {
            return HostedSurfaceStatus::InvalidArgument;
        }
        Message message;
        message.Kind = MessageKind::RecordingAcknowledgement;
        message.RecordingAcknowledgement = acknowledgement;
        return sendRecording(message);
    }

    void AttachCapturer() noexcept override
    {
        mIsCapturerAttached = true;
    }

    void DetachCapturer() noexcept override
    {
        mIsCapturerAttached = false;
    }

    [[nodiscard]] std::string_view GetCaptureRoot() const noexcept override
    {
        return mCaptureRoot.GetView();
    }

    bool TryTakeCaptureRequest(HostedCaptureRequest& outRequest) noexcept override
    {
        if (mIsCapturerAttached == false || mCaptureRequestCount == 0)
        {
            return false;
        }
        outRequest = mCaptureRequests[mCaptureRequestFirst];
        mCaptureRequestFirst = (mCaptureRequestFirst + 1) % MAX_HOSTED_CAPTURE_REQUESTS;
        --mCaptureRequestCount;
        return true;
    }

    HostedSurfaceStatus SendDebugText(const foundation::logging::DebugUpdate& update) noexcept override
    {
        Message message;
        message.Kind = MessageKind::DebugText;
        message.DebugText = update;
        return sendRecording(message);
    }

    HostedSurfaceStatus SendCaptureReport(const HostedCaptureReport& report) noexcept override
    {
        if (IsValidHostedCaptureReport(report) == false)
        {
            return HostedSurfaceStatus::InvalidArgument;
        }
        Message message;
        message.Kind = MessageKind::CaptureReport;
        message.CaptureReport = report;
        // Capture reports share the recording send room, which never takes the surface reserve.
        return sendRecording(message);
    }

    HostedSurfaceStatus SendSample(const HostedRecordingSample& sample) noexcept override
    {
        if (IsValidRecordingSample(sample) == false)
        {
            return HostedSurfaceStatus::InvalidArgument;
        }
        Message message;
        message.Kind = MessageKind::RecordingSample;
        message.RecordingSample = sample;
        return sendRecording(message);
    }

private:
    void applyReset(input::ResetReason reason, const input::FocusBaseline& baseline) noexcept
    {
        mRelativePointerMotion = {};
        if (reason == input::ResetReason::FocusEntered)
        {
            mIsFocused = true;
            mHeldKeys = baseline;
            mHeldKeys.Focused = true;
            deliverReset(reason, mHeldKeys);
            return;
        }
        if (reason == input::ResetReason::FocusLost && mIsFocused == false)
        {
            return;
        }
        // FocusLost and Overflow both cancel every held key without release edges.
        mIsFocused = false;
        mHeldKeys = {};
        deliverReset(reason, mHeldKeys);
    }

    void applyKey(const Message& message) noexcept
    {
        if (mIsFocused == false)
        {
            return;
        }
        mHeldKeys.Keys[input::KeyIndex(message.PhysicalKey)] = message.Transition == input::KeyTransition::Down;
        input::KeyboardRecord record;
        record.Source = input::RecordSource::Native;
        record.PhysicalKey = message.PhysicalKey;
        record.Transition = message.Transition;
        record.Repeat = message.IsRepeat;
        const KeyboardSink sink = GetKeyboardSink();
        if (sink.OnRecord != nullptr)
        {
            sink.OnRecord(sink.UserData, record);
        }
    }

    void deliverReset(input::ResetReason reason, const input::FocusBaseline& baseline) const noexcept
    {
        const KeyboardSink sink = GetKeyboardSink();
        if (sink.OnReset != nullptr)
        {
            sink.OnReset(sink.UserData, reason, baseline);
        }
    }

    /// A newly attached sink receives the current focus state first, as Cocoa does.
    void synchronizeSink() noexcept
    {
        const KeyboardSink sink = GetKeyboardSink();
        if (sink.UserData != mSynchronizedSink.UserData || sink.OnRecord != mSynchronizedSink.OnRecord ||
            sink.OnReset != mSynchronizedSink.OnReset)
        {
            mSynchronizedSink = sink;
            deliverReset(mIsFocused == true ? input::ResetReason::FocusEntered : input::ResetReason::FocusLost,
                         mHeldKeys);
        }
    }

    /// A minimized window publishes a zero extent, as WindowVisibility::Minimized requires.
    void publishExtent() noexcept
    {
        const bool isMinimized = mVisibility == WindowVisibility::Minimized;
        mNativeWindowInfo.Width = isMinimized == true ? 0 : mHostWidth;
        mNativeWindowInfo.Height = isMinimized == true ? 0 : mHostHeight;
    }

    void closeWindow() noexcept
    {
        if (mIsClosed == true)
        {
            return;
        }
        mIsClosed = true;
        mIsFocused = false;
        mHeldKeys = {};
        mRelativePointerMotion = {};
        mConnection.Reset();
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
        for (HostedSurfaceImages& retained : mPendingCopies)
        {
            retained = {};
        }
#endif
        mNativeWindowInfo.Width = 0;
        mNativeWindowInfo.Height = 0;
        mVisibility = WindowVisibility::Occluded;
        deliverReset(input::ResetReason::WindowClosed, mHeldKeys);
    }

private:
    SocketDescriptor mConnection;
    bool mShouldReceiveRelativePointer = false;
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    static constexpr usize MAX_PENDING_COPIES = MAX_QUEUED_RELEASES / HOSTED_SURFACE_IMAGE_COUNT;
    foundation::StaticArray<HostedSurfaceImages, MAX_PENDING_COPIES> mPendingCopies{};
#endif
    /// Authenticates Mach rendezvous messages (macOS only).
    [[maybe_unused]] Token mToken = {};
    RendezvousNonce mNonce = {};
    /// The consumer's adapter from the Welcome, when it announced one.
    bool mHasConsumerAdapter = false;
    HostedAdapterIdentity mConsumerAdapter = {};
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    RendezvousClient mRendezvous;
#endif
    foundation::StaticArray<uint8, SEND_BUFFER_BYTES> mSend = {};
    usize mSendSize = 0;
    foundation::StaticArray<HostedImageRelease, MAX_QUEUED_RELEASES> mReleases = {};
    usize mReleaseFirst = 0;
    usize mReleaseCount = 0;
    /// Announced, unreleased frames of a window that tracks frames; Sequence zero marks a free entry.
    foundation::StaticArray<AnnouncedFrame, MAX_QUEUED_RELEASES> mAnnounced = {};
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization): each element keeps its member initializers.
    foundation::StaticArray<HostedFrameNotice, MAX_HOSTED_FRAME_NOTICES> mFrameNotices = {};
    usize mFrameNoticeFirst = 0;
    usize mFrameNoticeCount = 0;
    bool mIsTrackingFrames = false;
    /// An announcement did not fit the table, so a release cannot be matched to its use of an image.
    bool mIsAnnouncementLost = false;
    bool mAreFrameNoticesLost = false;
    foundation::StaticArray<HostedRecordingRequest, MAX_HOSTED_RECORDING_REQUESTS> mRequests = {};
    usize mRequestFirst = 0;
    usize mRequestCount = 0;
    bool mIsRecorderAttached = false;
    foundation::StaticArray<HostedCaptureRequest, MAX_HOSTED_CAPTURE_REQUESTS> mCaptureRequests = {};
    usize mCaptureRequestFirst = 0;
    usize mCaptureRequestCount = 0;
    bool mIsCapturerAttached = false;
    foundation::StaticString<HOSTED_CAPTURE_ROOT_BYTES> mCaptureRoot;
    uint32 mLastGeneration = 0;
    foundation::uint64 mLastSequence = 0;
    bool mHasPresented = false;
    bool mIsChannelLost = false;
    foundation::StaticArray<uint8, RECEIVE_BUFFER_BYTES> mReceived = {};
    usize mReceivedSize = 0;
    uint32 mHostWidth = 0;
    uint32 mHostHeight = 0;
    bool mIsFocused = false;
    input::FocusBaseline mHeldKeys = {};
    KeyboardSink mSynchronizedSink = {};
    bool mIsClosed = false;
};

std::string_view GetRefusalName(HostedRefusal refusal) noexcept
{
    switch (refusal)
    {
        case HostedRefusal::None:
            return "none";
        case HostedRefusal::WrongUser:
            return "wrong user";
        case HostedRefusal::BadToken:
            return "bad token";
        case HostedRefusal::IncompatibleVersion:
            return "incompatible version";
        case HostedRefusal::MalformedHello:
            return "malformed hello";
        case HostedRefusal::HandshakeTimeout:
            return "handshake timeout";
    }
    return "unknown";
}

bool TryReadAddress(Token& outToken, SocketPath& outSocketPath) noexcept
{
    const char* valueOrNull = ::getenv(HOSTED_WINDOW_ENVIRONMENT_VARIABLE);
    return valueOrNull != nullptr && TryParseChannelAddress(valueOrNull, outToken, outSocketPath) == true;
}
} // namespace

bool IsRequested() noexcept
{
    return ::getenv(HOSTED_WINDOW_ENVIRONMENT_VARIABLE) != nullptr;
}

bool Initialize() noexcept
{
    Token token{};
    SocketPath socketPath;
    if (TryReadAddress(token, socketPath) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLATFORM,
                        "{} does not hold a valid hosted-window channel address",
                        std::string_view(HOSTED_WINDOW_ENVIRONMENT_VARIABLE));
        return false;
    }
    return true;
}

bool TrySendHello(NativeStream descriptor, const Token& token, bool shouldReceiveRelativePointer) noexcept
{
    Message hello;
    hello.Kind = MessageKind::Hello;
    hello.Version = PROTOCOL_VERSION;
    hello.KeyCount = static_cast<uint16>(input::KEY_COUNT);
    hello.SessionToken = token;
    hello.ShouldReceiveRelativePointer = shouldReceiveRelativePointer;
    foundation::StaticArray<uint8, MAX_MESSAGE_BYTES> bytes{};
    usize size = 0;
    usize sent = 0;
    // A fresh Unix socket always has room for one small message, so one send suffices.
    return TryEncodeMessage(hello, {bytes.GetData(), bytes.GetSize()}, size) == true &&
           SendSome(descriptor, {bytes.GetData(), size}, sent) == TransferStatus::Progress && sent == size;
}

foundation::UniquePtr<Window> OpenWindow(SocketDescriptor&& connection,
                                         const Token& token,
                                         const Window::CreateInfo& info,
                                         uint32 timeoutMilliseconds,
                                         HostedRefusal& outRefusal) noexcept
{
    SocketDescriptor owned(foundation::Move(connection));
    if (owned.IsOpen() == false)
    {
        return nullptr;
    }
    WindowHosted* allocationOrNull = new (std::nothrow) WindowHosted(info, foundation::Move(owned), token);
    foundation::UniquePtr<WindowHosted> window(allocationOrNull);
    if (window.Get() == nullptr || window->WaitForWelcome(timeoutMilliseconds, outRefusal) == false)
    {
        return nullptr;
    }
    Window* base = window.Release();
    return foundation::UniquePtr<Window>(base);
}

foundation::UniquePtr<Window> CreateWindow(const Window::CreateInfo& info) noexcept
{
    if (LUDUS_TARGET_OS != LUDUS_OS_MACOS && info.ShouldReceiveHostedRelativePointer == true)
    {
        LUDUS_LOG_ERROR(LOG_PLATFORM,
                        "Hosted relative pointer input requires macOS. Disable it to launch with keyboard input.");
        return nullptr;
    }
    Token token{};
    SocketPath socketPath;
    if (TryReadAddress(token, socketPath) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLATFORM,
                        "{} does not hold a valid hosted-window channel address",
                        std::string_view(HOSTED_WINDOW_ENVIRONMENT_VARIABLE));
        return nullptr;
    }
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    SocketDescriptor connection = ConnectToPipe(socketPath);
    if (connection.IsOpen() == false || TryConfigureSocket(connection.Get()) == false ||
        OpenPipePeer(connection.Get(), false).Get() == nullptr)
    {
        LUDUS_LOG_ERROR(LOG_PLATFORM, "Cannot connect to the hosted-window pipe. Restart Play from the editor.");
        return nullptr;
    }
#else
    sockaddr_un address{};
    static_assert(MAX_SOCKET_PATH_BYTES < sizeof(address.sun_path));
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, socketPath.GetData(), socketPath.GetSize());
    SocketDescriptor connection(::socket(AF_UNIX, SOCK_STREAM, 0));
    // Connect before switching to nonblocking I/O: local admission completes at once.
    if (connection.IsOpen() == false ||
        ::connect(connection.Get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
        TryConfigureSocket(connection.Get()) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLATFORM, "Cannot connect to the hosted-window endpoint");
        return nullptr;
    }
    uint32 peerUserId = 0;
    if (TryReadPeerUserId(connection.Get(), peerUserId) == false || peerUserId != GetCurrentUserId())
    {
        LUDUS_LOG_ERROR(LOG_PLATFORM, "The hosted-window endpoint runs under another user; refusing it");
        return nullptr;
    }
#endif
    if (TrySendHello(connection.Get(), token, info.ShouldReceiveHostedRelativePointer) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLATFORM, "Cannot send the hosted-window handshake");
        return nullptr;
    }
    HostedRefusal refusal = HostedRefusal::None;
    foundation::UniquePtr<Window> window =
        OpenWindow(foundation::Move(connection), token, info, WELCOME_TIMEOUT_MILLISECONDS, refusal);
    if (window.Get() == nullptr)
    {
        LUDUS_LOG_ERROR(LOG_PLATFORM,
                        "The hosted-window endpoint did not accept this window ({})",
                        GetRefusalName(refusal));
    }
    return window;
}
} // namespace ludus::platform::hosted
