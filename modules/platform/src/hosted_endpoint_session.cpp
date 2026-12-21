#include "internal/hosted_endpoint_session.hpp"

#include <ludus/foundation/logging/debug_text.hpp>

#include <cstring>

namespace ludus::platform::hosted
{
namespace
{
/// Welcome or overflow resize, visibility, overflow reset, focus and close.
constexpr usize MAX_SYNCHRONIZATION_MESSAGES = 5;
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
/// Rendezvous messages from other processes skipped while matching one Images message.
constexpr usize MAX_REJECTED_RENDEZVOUS_MESSAGES = 16;
#endif

bool IsValidVisibility(WindowVisibility visibility) noexcept
{
    return static_cast<uint8>(visibility) <= static_cast<uint8>(WindowVisibility::Minimized);
}
} // namespace

void EndpointSession::Configure(const Token& token, uint32 expectedUserId, const MirroredWindowState& state) noexcept
{
    mConnection.Reset();
    mToken = token;
    mExpectedUserId = expectedUserId;
    mState = state;
    mIsFocused = false;
    mHeldKeys = {};
    mIsCloseRequested = false;
    mIsResynchronizationPending = false;
    mPhase = SessionPhase::Idle;
    mConnectedAt = {};
    mHelloSize = 0;
    mPendingSize = 0;
    mLastRefusal = HostedRefusal::None;
    mRefusalCount = 0;
    mNonce = {};
    mHasConsumerAdapter = false;
    mConsumerAdapter = {};
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    mPeerProcess.Reset();
#else
    mPeerProcessId = -1;
#endif
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    mRendezvous.Stop();
#endif
    clearSurfaceState();
    mAdmittedProcessId = 0;
    mOutstandingRequests = {};
    mOutstandingRequestCount = 0;
    mLastRequest = 0;
    mLastStartedRecording = 0;
    for (HostedRecordingEvent& event : mRecordingEvents)
    {
        event = {};
    }
    mRecordingFirst = 0;
    mRecordingCount = 0;
    mDroppedRecordingEvents = 0;
    mOutstandingCaptures = {};
    mOutstandingCaptureCount = 0;
    mLastCaptureRequest = 0;
    mLastStartedCapture = 0;
    for (HostedCaptureReport& report : mCaptureReports)
    {
        report = {};
    }
    mCaptureReportFirst = 0;
    mCaptureReportCount = 0;
    mDroppedCaptureReports = 0;
    mDebugQueue.Clear();
}

void EndpointSession::SetConsumerAdapter(const HostedAdapterIdentity& adapter) noexcept
{
    mHasConsumerAdapter = true;
    mConsumerAdapter = adapter;
}

#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
bool EndpointSession::TryStartRendezvous(const RendezvousNonce& nonce) noexcept
{
    RendezvousName name;
    if (mPhase != SessionPhase::Idle || mRendezvous.IsStarted() == true ||
        TryFormatRendezvousName(nonce, name) == false || mRendezvous.TryStart(name) == false)
    {
        return false;
    }
    mNonce = nonce;
    return true;
}
#endif

void EndpointSession::clearSurfaceState() noexcept
{
    mReceivedSize = 0;
    for (HostedImageHandle& handle : mDescriptors)
    {
        handle.Reset();
    }
    mDescriptorCount = 0;
    for (HostedSurfaceEvent& event : mEvents)
    {
        event = {};
    }
    mEventFirst = 0;
    mEventCount = 0;
    mLastGeneration = 0;
    mDeferredReplyCount = 0;
}

bool EndpointSession::TryTakeSurfaceEvent(HostedSurfaceEvent& outEvent) noexcept
{
    if (mEventCount == 0)
    {
        return false;
    }
    outEvent = foundation::Move(mEvents[mEventFirst]);
    mEvents[mEventFirst] = {};
    mEventFirst = (mEventFirst + 1) % MAX_SURFACE_EVENTS;
    --mEventCount;
    return true;
}

bool EndpointSession::TryTakeRecordingEvent(HostedRecordingEvent& outEvent) noexcept
{
    if (mRecordingCount == 0)
    {
        return false;
    }
    outEvent = mRecordingEvents[mRecordingFirst];
    mRecordingFirst = (mRecordingFirst + 1) % MAX_RECORDING_EVENTS;
    --mRecordingCount;
    return true;
}

void EndpointSession::pushRecordingEvent(const HostedRecordingEvent& event, bool isAcknowledgement) noexcept
{
    const usize capacity =
        isAcknowledgement == true ? MAX_RECORDING_EVENTS : MAX_RECORDING_EVENTS - RECORDING_ACKNOWLEDGEMENT_RESERVE;
    if (mRecordingCount >= capacity)
    {
        ++mDroppedRecordingEvents;
        return;
    }
    mRecordingEvents[(mRecordingFirst + mRecordingCount) % MAX_RECORDING_EVENTS] = event;
    ++mRecordingCount;
}

void EndpointSession::pushDebugText(const foundation::logging::DebugUpdate& update) noexcept
{
    using foundation::logging::DebugAction;
    using foundation::logging::DebugUpdate;
    if (mDebugQueue.TryAdd(update) == true)
    {
        return;
    }
    // Under pressure, let a clear or retirement displace an ordinary sample. Preserve FIFO
    // order for the survivors so a pending watch cannot resurrect an owner after retirement.
    DebugUpdate discarded = update;
    if (update.Action == DebugAction::Retire || update.Action == DebugAction::Clear)
    {
        for (usize index = 0; index < mDebugQueue.GetSize(); ++index)
        {
            const DebugAction action = mDebugQueue[index].Action;
            if (action != DebugAction::Retire && (action != DebugAction::Clear || update.Action == DebugAction::Retire))
            {
                discarded = mDebugQueue[index];
                for (usize next = index + 1; next < mDebugQueue.GetSize(); ++next)
                {
                    mDebugQueue[next - 1] = mDebugQueue[next];
                }
                mDebugQueue[mDebugQueue.GetSize() - 1] = update;
                break;
            }
        }
    }
    DebugUpdate& first = mDebugQueue.GetFirst();
    constexpr uint32 MAX_DROPS = ~uint32{0};
    first.Dropped = discarded.Dropped >= MAX_DROPS - first.Dropped ? MAX_DROPS : first.Dropped + discarded.Dropped + 1;
}

bool EndpointSession::TryTakeDebugText(foundation::logging::DebugUpdate& outUpdate) noexcept
{
    if (mDebugQueue.IsEmpty() == true)
    {
        return false;
    }
    outUpdate = mDebugQueue.GetFirst();
    mDebugQueue.RemoveFirst();
    return true;
}

bool EndpointSession::TryTakeCaptureReport(HostedCaptureReport& outReport) noexcept
{
    if (mCaptureReportCount == 0)
    {
        return false;
    }
    outReport = mCaptureReports[mCaptureReportFirst];
    mCaptureReportFirst = (mCaptureReportFirst + 1) % MAX_CAPTURE_REPORTS;
    --mCaptureReportCount;
    return true;
}

bool EndpointSession::applyCaptureReport(const HostedCaptureReport& report) noexcept
{
    bool isAnswer = false;
    if (report.Request == 0)
    {
        // Progress names a capture started on this channel; an earlier one is a late report
        // the editor rejects, a later one was never requested.
        if (report.Capture > mLastStartedCapture)
        {
            return false;
        }
    }
    else
    {
        usize index = 0;
        while (index < mOutstandingCaptureCount && mOutstandingCaptures[index].Request != report.Request)
        {
            ++index;
        }
        // Every answer answers exactly one outstanding request of the same kind and capture.
        if (index == mOutstandingCaptureCount || mOutstandingCaptures[index].Kind != report.Kind ||
            mOutstandingCaptures[index].Capture != report.Capture)
        {
            return false;
        }
        for (usize i = index + 1; i < mOutstandingCaptureCount; ++i)
        {
            mOutstandingCaptures[i - 1] = mOutstandingCaptures[i];
        }
        --mOutstandingCaptureCount;
        isAnswer = true;
    }
    const usize capacity = isAnswer == true ? MAX_CAPTURE_REPORTS : MAX_CAPTURE_REPORTS - CAPTURE_ANSWER_RESERVE;
    if (mCaptureReportCount >= capacity)
    {
        ++mDroppedCaptureReports;
        return true;
    }
    mCaptureReports[(mCaptureReportFirst + mCaptureReportCount) % MAX_CAPTURE_REPORTS] = report;
    ++mCaptureReportCount;
    return true;
}

void EndpointSession::pushEvent(HostedSurfaceEvent&& event) noexcept
{
    mEvents[(mEventFirst + mEventCount) % MAX_SURFACE_EVENTS] = foundation::Move(event);
    ++mEventCount;
}

void EndpointSession::Admit(SocketDescriptor&& connection, foundation::time::Timestamp now) noexcept
{
    SocketDescriptor peer(foundation::Move(connection));
    if (mPhase != SessionPhase::Idle || peer.IsOpen() == false || TryConfigureSocket(peer.Get()) == false)
    {
        return;
    }
    mConnection = foundation::Move(peer);
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    mPeerProcess = OpenPipePeer(mConnection.Get(), true);
    if (mPeerProcess.Get() == nullptr)
    {
        refuse(HostedRefusal::WrongUser);
        return;
    }
    mAdmittedProcessId = GetPeerProcessIdentifier(mPeerProcess);
#else
    uint32 peerUserId = 0;
    int32 peerProcessId = -1;
    if (TryReadPeerUserId(mConnection.Get(), peerUserId) == false || peerUserId != mExpectedUserId ||
        TryReadPeerProcessId(mConnection.Get(), peerProcessId) == false)
    {
        refuse(HostedRefusal::WrongUser);
        return;
    }
    mPeerProcessId = peerProcessId;
    mAdmittedProcessId = peerProcessId > 0 ? static_cast<foundation::uint64>(peerProcessId) : 0;
#endif
    mPhase = SessionPhase::Handshaking;
    mConnectedAt = now;
    mHelloSize = 0;
}

void EndpointSession::Pump(foundation::time::Timestamp now) noexcept
{
    if (mPhase == SessionPhase::Handshaking)
    {
        receiveHello(now);
    }
    if (mPhase == SessionPhase::Connected)
    {
        flush();
    }
    if (mPhase == SessionPhase::Connected)
    {
        receiveFromWindow();
    }
}

void EndpointSession::Close() noexcept
{
    if (mPhase == SessionPhase::Connected)
    {
        disconnect();
        return;
    }
    mConnection.Reset();
    if (mPhase == SessionPhase::Handshaking)
    {
        mPhase = SessionPhase::Idle;
    }
}

void EndpointSession::refuse(HostedRefusal refusal) noexcept
{
    Message message;
    message.Kind = MessageKind::Refused;
    message.Refusal = refusal;
    foundation::StaticArray<uint8, MAX_MESSAGE_BYTES> bytes{};
    usize size = 0;
    usize sent = 0;
    // Best effort: the refused peer learns why unless its socket is already full.
    if (TryEncodeMessage(message, {bytes.GetData(), bytes.GetSize()}, size) == true)
    {
        static_cast<void>(SendSome(mConnection.Get(), {bytes.GetData(), size}, sent));
    }
    mConnection.Reset();
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    mPeerProcess.Reset();
#endif
    mPhase = SessionPhase::Idle;
    mHelloSize = 0;
    mLastRefusal = refusal;
    ++mRefusalCount;
}

void EndpointSession::receiveHello(foundation::time::Timestamp now) noexcept
{
    while (mHelloSize < mHelloBytes.GetSize())
    {
        usize received = 0;
        const TransferStatus status =
            ReceiveSome(mConnection.Get(),
                        {mHelloBytes.GetData() + mHelloSize, mHelloBytes.GetSize() - mHelloSize},
                        received);
        if (status == TransferStatus::WouldBlock)
        {
            break;
        }
        if (status != TransferStatus::Progress)
        {
            // The peer left before authenticating; nothing was admitted.
            mConnection.Reset();
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
            mPeerProcess.Reset();
#endif
            mPhase = SessionPhase::Idle;
            mHelloSize = 0;
            return;
        }
        mHelloSize += received;
    }

    Message hello;
    usize consumed = 0;
    const DecodeStatus decoded = TryDecodeMessage({mHelloBytes.GetData(), mHelloSize}, hello, consumed);
    if (decoded == DecodeStatus::NeedMore)
    {
        if (now.Nanoseconds >= mConnectedAt.Nanoseconds &&
            now.Nanoseconds - mConnectedAt.Nanoseconds > HANDSHAKE_TIMEOUT_NANOSECONDS)
        {
            refuse(HostedRefusal::HandshakeTimeout);
        }
        return;
    }
    if (decoded == DecodeStatus::Malformed || hello.Kind != MessageKind::Hello)
    {
        refuse(HostedRefusal::MalformedHello);
        return;
    }
    if (hello.Version != PROTOCOL_VERSION || hello.KeyCount != input::KEY_COUNT)
    {
        refuse(HostedRefusal::IncompatibleVersion);
        return;
    }
    if (AreTokensEqual(hello.SessionToken, mToken) == false)
    {
        refuse(HostedRefusal::BadToken);
        return;
    }
    if (consumed != mHelloSize)
    {
        // A version-1 window sends nothing until it has read the Welcome.
        refuse(HostedRefusal::MalformedHello);
        return;
    }
    mPhase = SessionPhase::Connected;
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    mShouldForwardRelativePointer = hello.ShouldReceiveRelativePointer;
#endif
    mPendingSize = 0;
    mIsResynchronizationPending = false;
    if (enqueueSynchronization(false) == false)
    {
        disconnect();
        return;
    }
    flush();
}

void EndpointSession::receiveFromWindow() noexcept
{
    while (mPhase == SessionPhase::Connected)
    {
        // Decode what is buffered first; a full event queue holds the rest back.
        while (mEventCount < MAX_SURFACE_EVENTS)
        {
            Message message;
            usize consumed = 0;
            const DecodeStatus decoded = TryDecodeMessage({mReceived.GetData(), mReceivedSize}, message, consumed);
            if (decoded == DecodeStatus::NeedMore)
            {
                break;
            }
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
            if (mPending.GetSize() - mPendingSize < HEADER_BYTES + IMAGES_COPIED_PAYLOAD_BYTES)
            {
                return;
            }
#endif
            if (decoded == DecodeStatus::Malformed || applyWindowMessage(message) == false)
            {
                disconnect();
                return;
            }
            std::memmove(mReceived.GetData(), mReceived.GetData() + consumed, mReceivedSize - consumed);
            mReceivedSize -= consumed;
        }
        if (mEventCount == MAX_SURFACE_EVENTS)
        {
            return;
        }
        usize received = 0;
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
        const TransferStatus status =
            ReceiveSome(mConnection.Get(),
                        {mReceived.GetData() + mReceivedSize, mReceived.GetSize() - mReceivedSize},
                        received);
#else
        foundation::StaticArray<int32, MAX_PENDING_DESCRIPTORS> descriptors{};
        usize descriptorCount = 0;
        const TransferStatus status =
            ReceiveWithDescriptors(mConnection.Get(),
                                   {mReceived.GetData() + mReceivedSize, mReceived.GetSize() - mReceivedSize},
                                   received,
                                   descriptors.GetData(),
                                   MAX_PENDING_DESCRIPTORS - mDescriptorCount,
                                   descriptorCount);
#endif
        if (status == TransferStatus::WouldBlock)
        {
            return;
        }
        if (status != TransferStatus::Progress)
        {
            disconnect();
            return;
        }
        mReceivedSize += received;
#if LUDUS_TARGET_OS != LUDUS_OS_WINDOWS
        for (usize i = 0; i < descriptorCount; ++i)
        {
            mDescriptors[mDescriptorCount] = HostedImageHandle::FromFileDescriptor(descriptors[i]);
            ++mDescriptorCount;
        }
#endif
    }
}

bool EndpointSession::applyRecordingMessage(const Message& message) noexcept
{
    HostedRecordingEvent event;
    if (message.Kind == MessageKind::RecordingSample)
    {
        // A sample names a recording started on this channel; an earlier one is delayed
        // data the editor rejects, a later one was never requested.
        if (message.RecordingSample.Recording > mLastStartedRecording)
        {
            return false;
        }
        event.Kind = HostedRecordingEventKind::Sample;
        event.Sample = message.RecordingSample;
        pushRecordingEvent(event, false);
        return true;
    }
    const HostedRecordingAcknowledgement& acknowledgement = message.RecordingAcknowledgement;
    usize index = 0;
    while (index < mOutstandingRequestCount && mOutstandingRequests[index].Request != acknowledgement.Request)
    {
        ++index;
    }
    // Every acknowledgement answers exactly one outstanding request of the same kind and recording.
    if (index == mOutstandingRequestCount || mOutstandingRequests[index].Kind != acknowledgement.Kind ||
        mOutstandingRequests[index].Recording != acknowledgement.Recording)
    {
        return false;
    }
    for (usize i = index + 1; i < mOutstandingRequestCount; ++i)
    {
        mOutstandingRequests[i - 1] = mOutstandingRequests[i];
    }
    --mOutstandingRequestCount;
    event.Kind = HostedRecordingEventKind::Acknowledgement;
    event.Acknowledgement = acknowledgement;
    pushRecordingEvent(event, true);
    return true;
}

bool EndpointSession::applyWindowMessage(const Message& message) noexcept
{
    if (message.Kind == MessageKind::RecordingSample || message.Kind == MessageKind::RecordingAcknowledgement)
    {
        return applyRecordingMessage(message);
    }
    if (message.Kind == MessageKind::DebugText)
    {
        pushDebugText(message.DebugText);
        return true;
    }
    if (message.Kind == MessageKind::CaptureReport)
    {
        return applyCaptureReport(message.CaptureReport);
    }
    if (message.Kind == MessageKind::Present)
    {
        // A frame of a later generation than any published one violates the protocol.
        if (message.Generation > mLastGeneration)
        {
            return false;
        }
        HostedSurfaceEvent event;
        event.Kind = HostedSurfaceEventKind::Present;
        event.Generation = message.Generation;
        event.Image = message.Image;
        event.Sequence = message.Sequence;
        pushEvent(foundation::Move(event));
        return true;
    }
    if (message.Kind != MessageKind::Images || message.Generation <= mLastGeneration)
    {
        // A window sends only Images, Present, recording and capture messages after its Hello.
        return false;
    }
    HostedSurfaceEvent event;
    event.Kind = HostedSurfaceEventKind::Images;
    HostedSurfaceImages& images = event.Images;
    images.Generation = message.Generation;
    images.Width = message.Width;
    images.Height = message.Height;
    images.Format = message.Format;
    images.AllocationSizes = message.AllocationSizes;
    images.MemoryTypeIndex = message.MemoryTypeIndex;
    images.DeviceUuid = message.DeviceUuid;
    images.DriverUuid = message.DriverUuid;
    if (tryAttachHandles(message, images) == false)
    {
        return false;
    }
    mLastGeneration = message.Generation;
    pushEvent(foundation::Move(event));
    return true;
}

bool EndpointSession::tryAttachHandles(const Message& message, HostedSurfaceImages& inoutImages) noexcept
{
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    if (message.HandleKind != HostedHandleKind::Win32SharedResource || mPeerProcess.Get() == nullptr)
    {
        return false;
    }
    for (usize i = 0; i < HOSTED_SURFACE_IMAGE_COUNT; ++i)
    {
        inoutImages.Handles[i] = DuplicateImageHandle(mPeerProcess, message.Win32HandleValues[i]);
        if (inoutImages.Handles[i].IsValid() == false)
        {
            return false;
        }
    }
    Message copied;
    copied.Kind = MessageKind::ImagesCopied;
    copied.Generation = message.Generation;
    return enqueue(copied);
#else
    if (message.HandleKind == HostedHandleKind::OpaqueFileDescriptor)
    {
        // The descriptors arrived with the first byte of this message, in send order.
        if (mDescriptorCount < HOSTED_SURFACE_IMAGE_COUNT)
        {
            return false;
        }
        for (usize i = 0; i < HOSTED_SURFACE_IMAGE_COUNT; ++i)
        {
            inoutImages.Handles[i] = foundation::Move(mDescriptors[i]);
        }
        for (usize i = HOSTED_SURFACE_IMAGE_COUNT; i < mDescriptorCount; ++i)
        {
            mDescriptors[i - HOSTED_SURFACE_IMAGE_COUNT] = foundation::Move(mDescriptors[i]);
        }
        mDescriptorCount -= HOSTED_SURFACE_IMAGE_COUNT;
        return true;
    }
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    // The window sends the Mach message before the socket message, so it is queued by now.
    for (usize attempt = 0; attempt < MAX_REJECTED_RENDEZVOUS_MESSAGES; ++attempt)
    {
        RendezvousImages received;
        const RendezvousReceiveStatus status =
            mRendezvous.TryReceive(mPeerProcessId, mExpectedUserId, mToken, received);
        if (status == RendezvousReceiveStatus::Rejected)
        {
            continue;
        }
        if (status != RendezvousReceiveStatus::Ok || received.Generation != message.Generation)
        {
            return false;
        }
        for (usize i = 0; i < HOSTED_SURFACE_IMAGE_COUNT; ++i)
        {
            inoutImages.Handles[i] = foundation::Move(received.Handles[i]);
        }
        return true;
    }
#    endif
    return false;
#endif
}

void EndpointSession::disconnect() noexcept
{
    mConnection.Reset();
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    mPeerProcess.Reset();
#endif
    mPhase = SessionPhase::Disconnected;
    mPendingSize = 0;
    mIsResynchronizationPending = false;
    clearSurfaceState();
}

bool EndpointSession::enqueue(const Message& message) noexcept
{
    usize size = 0;
    if (TryEncodeMessage(message, {mPending.GetData() + mPendingSize, mPending.GetSize() - mPendingSize}, size) ==
        false)
    {
        return false;
    }
    mPendingSize += size;
    return true;
}

Message EndpointSession::makeFocusMessage() const noexcept
{
    Message message;
    message.Kind = MessageKind::Reset;
    message.Reason = input::ResetReason::FocusEntered;
    message.Baseline = mHeldKeys;
    message.Baseline.Focused = true;
    return message;
}

bool EndpointSession::enqueueSynchronization(bool isOverflow) noexcept
{
    // Default-initialized: every Message member has a default member initializer.
    foundation::StaticArray<Message, MAX_SYNCHRONIZATION_MESSAGES> messages;
    usize count = 0;
    if (isOverflow == true)
    {
        messages[count].Kind = MessageKind::Resize;
        messages[count].Width = mState.Width;
        messages[count].Height = mState.Height;
        messages[count].Scale = mState.Scale;
        ++count;
        messages[count].Kind = MessageKind::Visibility;
        messages[count].Visibility = mState.Visibility;
        ++count;
        messages[count].Kind = MessageKind::Reset;
        messages[count].Reason = input::ResetReason::Overflow;
        ++count;
    }
    else
    {
        messages[count].Kind = MessageKind::Welcome;
        messages[count].Width = mState.Width;
        messages[count].Height = mState.Height;
        messages[count].Scale = mState.Scale;
        messages[count].Visibility = mState.Visibility;
        messages[count].Nonce = mNonce;
        messages[count].HasConsumerAdapter = mHasConsumerAdapter;
        messages[count].DeviceUuid = mConsumerAdapter.DeviceUuid;
        messages[count].DriverUuid = mConsumerAdapter.DriverUuid;
        ++count;
    }
    if (mIsFocused == true)
    {
        messages[count] = makeFocusMessage();
        ++count;
    }
    if (mIsCloseRequested == true)
    {
        messages[count].Kind = MessageKind::Close;
        ++count;
    }
    // All or nothing, so the window never sees half a synchronization.
    const usize start = mPendingSize;
    for (usize i = 0; i < count; ++i)
    {
        if (enqueue(messages[i]) == false)
        {
            mPendingSize = start;
            return false;
        }
    }
    return true;
}

HostedEndpointStatus EndpointSession::send(const Message& message, bool shouldResynchronizeOnOverflow) noexcept
{
    if (mPhase != SessionPhase::Connected)
    {
        return HostedEndpointStatus::NotConnected;
    }
    if (mIsResynchronizationPending == true || enqueue(message) == false)
    {
        mIsResynchronizationPending = mIsResynchronizationPending == true || shouldResynchronizeOnOverflow == true;
        return HostedEndpointStatus::Overflow;
    }
    flush();
    return mPhase == SessionPhase::Connected ? HostedEndpointStatus::Ok : HostedEndpointStatus::NotConnected;
}

void EndpointSession::flush() noexcept
{
    while (mPhase == SessionPhase::Connected)
    {
        while (mPendingSize > 0)
        {
            usize sent = 0;
            const TransferStatus status = SendSome(mConnection.Get(), {mPending.GetData(), mPendingSize}, sent);
            if (status == TransferStatus::WouldBlock)
            {
                return;
            }
            if (status != TransferStatus::Progress)
            {
                disconnect();
                return;
            }
            std::memmove(mPending.GetData(), mPending.GetData() + sent, mPendingSize - sent);
            mPendingSize -= sent;
        }
        bool hasQueued = false;
        if (mIsResynchronizationPending == true)
        {
            if (enqueueSynchronization(true) == false)
            {
                return;
            }
            mIsResynchronizationPending = false;
            hasQueued = true;
        }
        hasQueued = flushDeferredReplies() == true || hasQueued == true;
        if (hasQueued == false)
        {
            return;
        }
    }
}

bool EndpointSession::flushDeferredReplies() noexcept
{
    usize queued = 0;
    while (queued < mDeferredReplyCount)
    {
        const DeferredSurfaceReply& reply = mDeferredReplies[queued];
        Message message;
        message.Kind = reply.Kind;
        message.Generation = reply.Generation;
        message.Image = reply.Image;
        message.Sequence = reply.Sequence;
        if (enqueue(message) == false)
        {
            break;
        }
        ++queued;
    }
    for (usize i = queued; i < mDeferredReplyCount; ++i)
    {
        mDeferredReplies[i - queued] = mDeferredReplies[i];
    }
    mDeferredReplyCount -= queued;
    return queued > 0;
}

HostedEndpointStatus EndpointSession::SendResize(uint32 width, uint32 height, float32 scale) noexcept
{
    if (mIsCloseRequested == true)
    {
        return HostedEndpointStatus::InvalidState;
    }
    if (width > MAX_EXTENT_PIXELS || height > MAX_EXTENT_PIXELS || IsValidScale(scale) == false)
    {
        return HostedEndpointStatus::InvalidArgument;
    }
    mState.Width = width;
    mState.Height = height;
    mState.Scale = scale;
    Message message;
    message.Kind = MessageKind::Resize;
    message.Width = width;
    message.Height = height;
    message.Scale = scale;
    return send(message);
}

HostedEndpointStatus EndpointSession::SendVisibility(WindowVisibility visibility) noexcept
{
    if (mIsCloseRequested == true)
    {
        return HostedEndpointStatus::InvalidState;
    }
    if (IsValidVisibility(visibility) == false)
    {
        return HostedEndpointStatus::InvalidArgument;
    }
    mState.Visibility = visibility;
    Message message;
    message.Kind = MessageKind::Visibility;
    message.Visibility = visibility;
    return send(message);
}

HostedEndpointStatus EndpointSession::SendFocusEntered(const input::FocusBaseline& baseline) noexcept
{
    if (mIsCloseRequested == true)
    {
        return HostedEndpointStatus::InvalidState;
    }
    mIsFocused = true;
    mHeldKeys = {};
    mHeldKeys.Focused = true;
    for (usize i = 0; i < input::KEY_COUNT; ++i)
    {
        mHeldKeys.Keys[i] = baseline.Keys[i] == true && input::IsValidKey(static_cast<input::Key>(i)) == true;
    }
    return send(makeFocusMessage());
}

HostedEndpointStatus EndpointSession::SendFocusLost() noexcept
{
    if (mIsCloseRequested == true)
    {
        return HostedEndpointStatus::InvalidState;
    }
    if (mIsFocused == false)
    {
        return HostedEndpointStatus::Ok;
    }
    mIsFocused = false;
    mHeldKeys = {};
    Message message;
    message.Kind = MessageKind::Reset;
    message.Reason = input::ResetReason::FocusLost;
    return send(message);
}

HostedEndpointStatus EndpointSession::SendKey(input::Key key, input::KeyTransition transition, bool isRepeat) noexcept
{
    if (input::IsValidKey(key) == false ||
        static_cast<uint8>(transition) > static_cast<uint8>(input::KeyTransition::Up))
    {
        return HostedEndpointStatus::InvalidArgument;
    }
    if (mIsCloseRequested == true || mIsFocused == false)
    {
        return HostedEndpointStatus::InvalidState;
    }
    mHeldKeys.Keys[input::KeyIndex(key)] = transition == input::KeyTransition::Down;
    Message message;
    message.Kind = MessageKind::Key;
    message.PhysicalKey = key;
    message.Transition = transition;
    message.IsRepeat = isRepeat;
    return send(message);
}

bool EndpointSession::ShouldForwardRelativePointer() const noexcept
{
    return mPhase == SessionPhase::Connected && mShouldForwardRelativePointer == true && mIsCloseRequested == false;
}

HostedEndpointStatus EndpointSession::SendRelativePointerMotion(const input::RelativePointerMotion& motion) noexcept
{
    if (IsValidPointerMotion(motion) == false)
    {
        return HostedEndpointStatus::InvalidArgument;
    }
    if (ShouldForwardRelativePointer() == false || mIsFocused == false)
    {
        return HostedEndpointStatus::InvalidState;
    }
    // Dropping a delta at saturation does not invalidate held keys. Leave the existing
    // keyboard/focus resynchronization policy to the stateful messages.
    Message message;
    message.Kind = MessageKind::RelativePointerMotion;
    message.PointerMotion = motion;
    return send(message, false);
}

HostedEndpointStatus EndpointSession::SendClose() noexcept
{
    if (mIsCloseRequested == true)
    {
        return HostedEndpointStatus::InvalidState;
    }
    mIsCloseRequested = true;
    Message message;
    message.Kind = MessageKind::Close;
    return send(message);
}
} // namespace ludus::platform::hosted

namespace ludus::platform::hosted
{
HostedEndpointStatus EndpointSession::SendRelease(uint32 generation, uint32 image, foundation::uint64 sequence) noexcept
{
    if (generation == 0 || image >= HOSTED_SURFACE_IMAGE_COUNT || sequence == 0)
    {
        return HostedEndpointStatus::InvalidArgument;
    }
    return sendSurfaceReply(
        { .Kind = MessageKind::Release, .Generation = generation, .Image = image, .Sequence = sequence });
}

HostedEndpointStatus
EndpointSession::SendPresented(uint32 generation, uint32 image, foundation::uint64 sequence) noexcept
{
    if (generation == 0 || image >= HOSTED_SURFACE_IMAGE_COUNT || sequence == 0)
    {
        return HostedEndpointStatus::InvalidArgument;
    }
    return sendSurfaceReply(
        { .Kind = MessageKind::Presented, .Generation = generation, .Image = image, .Sequence = sequence });
}

HostedEndpointStatus EndpointSession::sendSurfaceReply(const DeferredSurfaceReply& reply) noexcept
{
    if (mPhase != SessionPhase::Connected)
    {
        return HostedEndpointStatus::NotConnected;
    }
    // A reply is never dropped: the producer could not reuse a released image, and a Presented
    // must reach the window before its image's Release. Replies that do not fit wait, in order,
    // until the queue drains.
    if (mIsResynchronizationPending == true || mDeferredReplyCount > 0)
    {
        if (mDeferredReplyCount == MAX_DEFERRED_SURFACE_REPLIES)
        {
            return HostedEndpointStatus::Overflow;
        }
        mDeferredReplies[mDeferredReplyCount] = reply;
        ++mDeferredReplyCount;
        flush();
        return mPhase == SessionPhase::Connected ? HostedEndpointStatus::Ok : HostedEndpointStatus::NotConnected;
    }
    Message message;
    message.Kind = reply.Kind;
    message.Generation = reply.Generation;
    message.Image = reply.Image;
    message.Sequence = reply.Sequence;
    if (enqueue(message) == false)
    {
        mDeferredReplies[0] = reply;
        mDeferredReplyCount = 1;
    }
    flush();
    return mPhase == SessionPhase::Connected ? HostedEndpointStatus::Ok : HostedEndpointStatus::NotConnected;
}

HostedEndpointStatus EndpointSession::SendRecordingRequest(const HostedRecordingRequest& request) noexcept
{
    if (IsValidRecordingRequest(request) == false || request.Request <= mLastRequest ||
        (request.Kind == HostedRecordingRequestKind::Start && request.Recording <= mLastStartedRecording) ||
        (request.Kind == HostedRecordingRequestKind::Stop && request.Recording > mLastStartedRecording))
    {
        return HostedEndpointStatus::InvalidArgument;
    }
    if (mPhase != SessionPhase::Connected)
    {
        return HostedEndpointStatus::NotConnected;
    }
    if (mIsCloseRequested == true || mOutstandingRequestCount == MAX_HOSTED_RECORDING_REQUESTS)
    {
        return HostedEndpointStatus::InvalidState;
    }
    Message message;
    message.Kind = MessageKind::RecordingRequest;
    message.RecordingRequest = request;
    // A request is never dropped silently: without room it is refused, not queued, and
    // the window's state is resynchronized as for any other dropped message.
    const HostedEndpointStatus status = send(message);
    if (status != HostedEndpointStatus::Ok)
    {
        return status;
    }
    mLastRequest = request.Request;
    if (request.Kind == HostedRecordingRequestKind::Start)
    {
        mLastStartedRecording = request.Recording;
    }
    mOutstandingRequests[mOutstandingRequestCount] = request;
    ++mOutstandingRequestCount;
    return HostedEndpointStatus::Ok;
}

HostedEndpointStatus EndpointSession::SendCaptureRequest(const HostedCaptureRequest& request) noexcept
{
    if (IsValidHostedCaptureRequest(request) == false || request.Request <= mLastCaptureRequest ||
        (request.Kind == HostedCaptureRequestKind::Capture && request.Capture <= mLastStartedCapture) ||
        (request.Kind == HostedCaptureRequestKind::Cancel && request.Capture > mLastStartedCapture))
    {
        return HostedEndpointStatus::InvalidArgument;
    }
    if (mPhase != SessionPhase::Connected)
    {
        return HostedEndpointStatus::NotConnected;
    }
    if (mIsCloseRequested == true || mOutstandingCaptureCount == MAX_HOSTED_CAPTURE_REQUESTS)
    {
        return HostedEndpointStatus::InvalidState;
    }
    Message message;
    message.Kind = MessageKind::CaptureRequest;
    message.CaptureRequest = request;
    // As for recording, a request without send room is refused rather than queued.
    const HostedEndpointStatus status = send(message);
    if (status != HostedEndpointStatus::Ok)
    {
        return status;
    }
    mLastCaptureRequest = request.Request;
    if (request.Kind == HostedCaptureRequestKind::Capture)
    {
        mLastStartedCapture = request.Capture;
    }
    mOutstandingCaptures[mOutstandingCaptureCount] = request;
    ++mOutstandingCaptureCount;
    return HostedEndpointStatus::Ok;
}
} // namespace ludus::platform::hosted
