#include "internal/control_replies.h"

#include "internal/control_channel.h"
#include "internal/protocol_codec.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/strings/status.hpp>
#include <ludus/runtime/game_host/protocol.h>

#include <string>
#include <string_view>

namespace ludus::runtime::game_host::control_channel
{
namespace
{
using foundation::Array;
using foundation::int32;
using foundation::Move;
using foundation::StringStatus;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
using protocol::Message;
LUDUS_DEFINE_LOG_CATEGORY(LOG_CONTROL_REPLIES, "GameHost");

constexpr usize TERMINAL_RESERVE_BYTES = 4096;
constexpr usize TERMINAL_EXTRA_FRAMES = 2;
constexpr int32 MAX_TERMINAL_FLUSH_ATTEMPTS = 100;
constexpr int32 TERMINAL_FLUSH_WAIT_MILLISECONDS = 2;
} // namespace

ControlReplies::ControlReplies(const Endpoint& endpoint) noexcept
    : mDescriptor(endpoint.Descriptor), mProjectEpoch(endpoint.ProjectEpoch)
{
    // Queue growth can retry a failed initial reservation.
    (void)mOutput.TryEnsureCapacity(protocol::kMaxPendingCommands + TERMINAL_EXTRA_FRAMES);
    (void)mResults.TryEnsureCapacity(protocol::kMaxRetainedResults);
    if (mDescriptor >= 0 && Open(mDescriptor) == false)
    {
        LUDUS_LOG_ERROR(LOG_CONTROL_REPLIES, "control channel could not be prepared for nonblocking use");
        mHasFailed = true;
    }
}

void ControlReplies::Emit(const Message& message, bool isPriority) noexcept
{
    if (mDescriptor < 0)
    {
        return;
    }
    Message event = message;
    event.SetHexId("epoch", mProjectEpoch);
    const std::string payload = event.Serialize();
    Array<uint8> frame;
    if (protocol::EncodeFrame(payload, frame) == false)
    {
        if (payload.size() <= protocol::kMaxControlFrameBytes)
        {
            latchAllocationFailure(); // An in-bound frame failed to allocate.
        }
        return;
    }
    const usize budget = protocol::kMaxCommandQueueBytes - (isPriority == true ? 0 : TERMINAL_RESERVE_BYTES);
    const usize frameBudget = protocol::kMaxPendingCommands + (isPriority == true ? TERMINAL_EXTRA_FRAMES : 0);
    if (mOutputBytes > budget || frame.GetSize() > budget - mOutputBytes || mOutput.GetSize() >= frameBudget)
    {
        // Backpressure leaves partial frames untouched. Status can reconcile retained outcomes.
        return;
    }
    const usize frameBytes = frame.GetSize();
    if (mOutput.TryAdd({Move(frame), 0}) == false)
    {
        latchAllocationFailure();
        return;
    }
    mOutputBytes += frameBytes;
    Flush();
}

void ControlReplies::EmitResult(const Message& message, uint64 requestId, bool isPriority) noexcept
{
    if (mShouldRetainPending == true && mPendingRequest == requestId)
    {
        mShouldRetainPending = false;
        if (mResults.TryAdd({requestId, Move(mPendingPayload), message}) == false)
        {
            latchAllocationFailure();
            return;
        }
    }
    Emit(message, isPriority);
}

void ControlReplies::Flush() noexcept
{
    while (mOutput.IsEmpty() == false && mHasFailed == false)
    {
        OutputFrame& frame = mOutput.GetFirst();
        usize sent = 0;
        const TransferStatus status =
            Send(mDescriptor, frame.Bytes.GetData() + frame.Offset, frame.Bytes.GetSize() - frame.Offset, sent);
        if (status == TransferStatus::WouldBlock)
        {
            return;
        }
        if (status != TransferStatus::Transferred)
        {
            mHasFailed = true;
            return;
        }
        frame.Offset += sent;
        mOutputBytes -= sent;
        if (frame.Offset == frame.Bytes.GetSize())
        {
            mOutput.RemoveAt(0);
        }
    }
}

void ControlReplies::FlushTerminal() noexcept
{
    // Bound Stop latency even if the client stops reading.
    for (int32 i = 0; i < MAX_TERMINAL_FLUSH_ATTEMPTS && mOutput.IsEmpty() == false && mHasFailed == false; ++i)
    {
        Flush();
        if (mOutput.IsEmpty() == false)
        {
            WaitWritable(mDescriptor, TERMINAL_FLUSH_WAIT_MILLISECONDS);
        }
    }
}

bool ControlReplies::HasRoomForPropertyReply(usize payloadBytes, usize frameCount) const noexcept
{
    return mOutputBytes + payloadBytes + frameCount * protocol::CONTROL_FRAME_PREFIX_BYTES + TERMINAL_RESERVE_BYTES <=
               protocol::kMaxCommandQueueBytes &&
           mOutput.GetSize() + frameCount + 1 <= protocol::kMaxPendingCommands;
}

void ControlReplies::ResetPendingResult() noexcept
{
    mShouldRetainPending = false;
}

MutationAdmission ControlReplies::AdmitMutation(const Message& command, uint64 requestId) noexcept
{
    const std::string payload = command.Serialize();
    for (const RetainedResult& retained : mResults)
    {
        if (retained.RequestId == requestId)
        {
            if (retained.Payload.GetView() != payload)
            {
                return MutationAdmission::PayloadMismatch;
            }
            Emit(retained.Reply);
            return MutationAdmission::Replayed;
        }
    }
    if (requestId <= mHighestMutationRequest)
    {
        return MutationAdmission::OutcomeExpired;
    }
    if (mResults.GetSize() >= protocol::kMaxRetainedResults || mOutputBytes > protocol::kMaxCommandQueueBytes / 2 ||
        mOutput.GetSize() >= protocol::kMaxPendingCommands / 2)
    {
        return MutationAdmission::Busy;
    }
    if (mPendingPayload.TryAssign(payload) != StringStatus::Ok)
    {
        latchAllocationFailure();
        return MutationAdmission::ChannelFailed;
    }
    mPendingRequest = requestId;
    mHighestMutationRequest = requestId;
    mShouldRetainPending = true;
    return MutationAdmission::Accepted;
}

void ControlReplies::Acknowledge(uint64 requestId) noexcept
{
    for (usize i = 0; i < mResults.GetSize(); ++i)
    {
        if (mResults[i].RequestId == requestId)
        {
            mResults.RemoveAt(i);
            return;
        }
    }
}

void ControlReplies::WriteReconciliation(uint64 requestId, Message& inoutReply) const noexcept
{
    inoutReply.SetHexId("reconciled_request", requestId);
    inoutReply.SetString("reconciled_status", "NotRetained");
    for (const RetainedResult& retained : mResults)
    {
        if (retained.RequestId == requestId)
        {
            std::string_view status;
            (void)retained.Reply.GetStringView("status", status);
            inoutReply.SetString("reconciled_status", status);
            return;
        }
    }
}

void ControlReplies::WriteLastResult(Message& inoutReply) const noexcept
{
    if (mResults.IsEmpty() == false)
    {
        const RetainedResult& last = mResults.GetLast();
        inoutReply.SetHexId("last_request", last.RequestId);
        std::string_view status;
        (void)last.Reply.GetStringView("status", status);
        inoutReply.SetString("last_status", status);
    }
}

void ControlReplies::latchAllocationFailure() noexcept
{
    // A dropped outcome cannot be reconciled. Terminate the control session like a send failure.
    LUDUS_LOG_ERROR(LOG_CONTROL_REPLIES, "control-channel output allocation failed");
    mHasFailed = true;
}
} // namespace ludus::runtime::game_host::control_channel
