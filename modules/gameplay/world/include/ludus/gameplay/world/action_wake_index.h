#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/world/entity_id.h>

namespace ludus::gameplay::world
{
/// Identity of one wait scheduled by one index. Re-arming a slot issues a different ticket.
struct ActionWaitTicket final
{
    /// Process-local index lifetime. Do not serialize this value.
    foundation::uint64 Owner = 0;
    /// Monotonic wait number within Owner.
    foundation::uint64 Sequence = 0;
    /// Caller-assigned stable action slot, zero based.
    foundation::usize Slot = 0;
    /// Compare all identity fields.
    [[nodiscard]] LUDUS_INLINE constexpr bool operator==(const ActionWaitTicket&) const noexcept = default;
};

/// The notification that made a captured wait eligible.
enum class ActionWakeReason : foundation::uint8
{
    /// Ordinary fixed-tick cadence or a timeout, as interpreted by the action.
    Deadline,
    /// Addressed event delivered before capture.
    Event,
};

/// A captured notification. Validate its ticket with Consume before stepping the action.
struct ActionWake final
{
    /// Identity of the wait to consume.
    ActionWaitTicket Ticket{};
    /// Eligible fixed tick.
    foundation::uint64 Tick = 0;
    /// Cause chosen at capture.
    ActionWakeReason Reason = ActionWakeReason::Deadline;
};

/// Storage and starting tick for a native action wake index.
struct ActionWakeIndexConfiguration final
{
    /// Number of stable action slots to reserve. Must be positive.
    foundation::usize SlotCount = 0;
    /// Last completed fixed tick. The first capture uses the following tick.
    foundation::uint64 CompletedTick = 0;
};

/// Single-owner fixed-tick index for native action waits. Holds one wait per caller-assigned slot.
/// The caller owns action state and supplies stable slots in the order it wants equal-tick wakes dispatched.
/// Initialization reserves all storage. Scheduling, addressed signalling and cancellation cost O(log slots);
/// capture drains only the due prefix of the index, and an idle tick checks only its root.
/// Deliver addressed events before Capture. Between Capture and dispatch the owner may cancel captured waits.
/// This index has no synchronization and the owner must use it from one simulation thread.
class ActionWakeIndex final
{
public:
    /// Construct an empty, uninitialized index.
    ActionWakeIndex() noexcept = default;
    /// Index lifetime and its outstanding waits have one owner.
    ActionWakeIndex(const ActionWakeIndex&) = delete;
    /// Index lifetime and its outstanding waits have one owner.
    ActionWakeIndex& operator=(const ActionWakeIndex&) = delete;

    /// Reserve storage for the configured slots and start after the configured completed tick.
    /// Returns InvalidConfiguration for zero slots or an already initialized index, AllocationFailure if storage
    /// cannot be reserved, or IdentityExhausted if an index lifetime cannot be issued. Failure has no effect.
    [[nodiscard]] Status TryInitialize(ActionWakeIndexConfiguration configuration) noexcept;

    /// Schedule an empty stable slot at a deadline strictly after the last captured tick. Set canReceiveEvent for
    /// an addressed wait with a timeout. On failure outTicket is unchanged and no wait is scheduled.
    /// Returns InvalidConfiguration for an invalid slot or deadline, InvalidPhase for an occupied slot, or
    /// IdentityExhausted when no further ticket can be issued.
    [[nodiscard]] Status Schedule(foundation::usize slot,
                                  foundation::uint64 deadline,
                                  bool canReceiveEvent,
                                  ActionWaitTicket& outTicket) noexcept;

    /// Replace a pending or captured wait in its slot with a new ticket and deadline.
    /// A deadline at or before the last capture returns InvalidConfiguration. A stale ticket returns InvalidPhase.
    /// On any failure, including IdentityExhausted, the old wait and outTicket are preserved.
    [[nodiscard]] Status Reschedule(ActionWaitTicket ticket,
                                    foundation::uint64 deadline,
                                    bool canReceiveEvent,
                                    ActionWaitTicket& outTicket) noexcept;

    /// Make a matching event wait eligible on the next capture. Returns false without change for a stale ticket,
    /// a deadline-only wait, an already selected event, a captured wait, or tick exhaustion.
    [[nodiscard]] bool Signal(ActionWaitTicket ticket) noexcept;

    /// Revoke a pending or captured wait. Returns false for a stale or already consumed ticket.
    [[nodiscard]] bool Cancel(ActionWaitTicket ticket) noexcept;

    /// Capture the next consecutive tick in eligible tick and stable slot order. Events selected before capture
    /// win ties with timeouts. Returns InvalidPhase without change if a prior batch still needs delivery or the
    /// tick is out of sequence. On success the view is valid until the next successful capture or destruction.
    [[nodiscard]] Status Capture(foundation::uint64 tick,
                                 foundation::BorrowedView<const ActionWake>& outWakes) noexcept;

    /// Accept one matching captured ticket before stepping the action. Returns false for cancelled, pending,
    /// already consumed, or foreign tickets. Successful consumption frees the slot for a new wait.
    [[nodiscard]] bool Consume(ActionWaitTicket ticket) noexcept;

    /// Number of waits still scheduled, excluding those in the captured batch.
    [[nodiscard]] foundation::usize GetScheduledCount() const noexcept;

    /// Payload bytes reserved by owned arrays, excluding this object and allocator overhead.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetReservedBytes() const noexcept
    {
        return mEntries.GetCapacity() * sizeof(Entry) + mHeap.GetCapacity() * sizeof(foundation::usize) +
               mCaptured.GetCapacity() * sizeof(ActionWake);
    }

private:
    /// @cond INTERNAL
    struct Entry final
    {
        foundation::uint64 Sequence = 0;
        foundation::uint64 Tick = 0;
        foundation::usize Position = 0;
        ActionWakeReason Reason = ActionWakeReason::Deadline;
        bool CanReceiveEvent = false;
        bool IsCaptured = false;
    };
    /// @endcond

    [[nodiscard]] Entry* findOrNull(ActionWaitTicket ticket) noexcept;
    [[nodiscard]] bool isBefore(foundation::usize leftSlot, foundation::usize rightSlot) const noexcept;
    void setPosition(foundation::usize position, foundation::usize slot) noexcept;
    void siftUp(foundation::usize position, foundation::usize slot) noexcept;
    void siftDown(foundation::usize position, foundation::usize slot) noexcept;
    void removeScheduled(foundation::usize position) noexcept;

    foundation::Array<Entry> mEntries;
    foundation::Array<foundation::usize> mHeap;
    foundation::Array<ActionWake> mCaptured;
    foundation::uint64 mOwner = 0;
    foundation::uint64 mLastTick = 0;
    foundation::uint64 mLastSequence = 0;
    foundation::usize mScheduledCount = 0;
    foundation::usize mUnconsumedCount = 0;
};
} // namespace ludus::gameplay::world
