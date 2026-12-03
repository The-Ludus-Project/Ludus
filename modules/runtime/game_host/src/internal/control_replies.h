#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/protocol_codec.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/strings/string.hpp>

namespace ludus::runtime::game_host::control_channel
{
enum class MutationAdmission : foundation::uint8
{
    Accepted,
    Replayed,
    PayloadMismatch,
    OutcomeExpired,
    Busy,
    ChannelFailed,
};

// The host thread owns this reply stream and result ledger. The inherited
// descriptor is borrowed. Partial writes retain their position in the first
// frame, and the ledger retains complete outcomes independently of the stream.
class ControlReplies final
{
public:
    struct Endpoint
    {
        foundation::int32 Descriptor = -1;
        foundation::uint64 ProjectEpoch = 1;
    };

    explicit ControlReplies(const Endpoint& endpoint) noexcept;

    [[nodiscard]] LUDUS_INLINE foundation::int32 GetDescriptor() const noexcept
    {
        return mDescriptor;
    }
    [[nodiscard]] LUDUS_INLINE bool HasFailed() const noexcept
    {
        return mHasFailed;
    }
    [[nodiscard]] LUDUS_INLINE foundation::usize GetRetainedCount() const noexcept
    {
        return mResults.GetSize();
    }

    void Emit(const protocol::Message& message, bool isPriority = false) noexcept;
    void EmitResult(const protocol::Message& message, foundation::uint64 requestId, bool isPriority) noexcept;
    void Flush() noexcept;
    void FlushTerminal() noexcept;
    // payloadBytes excludes framing. Both counts are already bounded by the property exchange.
    [[nodiscard]] bool HasRoomForPropertyReply(foundation::usize payloadBytes,
                                               foundation::usize frameCount) const noexcept;

    // Clear the previous command's retention intent before admitting the next
    // valid envelope. Replay occurs before checking the current generation.
    void ResetPendingResult() noexcept;
    [[nodiscard]] MutationAdmission AdmitMutation(const protocol::Message& command,
                                                  foundation::uint64 requestId) noexcept;
    void Acknowledge(foundation::uint64 requestId) noexcept;
    void WriteReconciliation(foundation::uint64 requestId, protocol::Message& inoutReply) const noexcept;
    void WriteLastResult(protocol::Message& inoutReply) const noexcept;

private:
    void latchAllocationFailure() noexcept;

    struct OutputFrame
    {
        foundation::Array<foundation::uint8> Bytes;
        foundation::usize Offset = 0;
    };

    struct RetainedResult
    {
        foundation::uint64 RequestId = 0;
        foundation::String Payload;
        protocol::Message Reply;
    };

    foundation::int32 mDescriptor;
    foundation::uint64 mProjectEpoch;
    foundation::Array<OutputFrame> mOutput;
    foundation::usize mOutputBytes = 0;
    bool mHasFailed = false;
    foundation::Array<RetainedResult> mResults;
    foundation::uint64 mPendingRequest = 0;
    foundation::String mPendingPayload;
    bool mShouldRetainPending = false;
    foundation::uint64 mHighestMutationRequest = 0;
};
} // namespace ludus::runtime::game_host::control_channel
