#include <ludus/gameplay/world/action_wake_index.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/identity/lifetime.hpp>

namespace ludus::gameplay::world
{
using namespace foundation;

Status ActionWakeIndex::TryInitialize(ActionWakeIndexConfiguration configuration) noexcept
{
    const usize slotCount = configuration.SlotCount;
    if (slotCount == 0 || mOwner != 0)
    {
        return Status::InvalidConfiguration;
    }
    Array<Entry> entries;
    Array<usize> heap;
    Array<ActionWake> captured;
    if (entries.TryResize(slotCount) == false || heap.TryResize(slotCount) == false ||
        captured.TryResize(slotCount) == false)
    {
        return Status::AllocationFailure;
    }
    if (identity::TryIssueLifetimeId(mOwner) != identity::LifetimeIdStatus::Success)
    {
        return Status::IdentityExhausted;
    }
    mEntries = Move(entries);
    mHeap = Move(heap);
    mCaptured = Move(captured);
    mLastTick = configuration.CompletedTick;
    return Status::Success;
}

Status
ActionWakeIndex::Schedule(usize slot, uint64 deadline, bool canReceiveEvent, ActionWaitTicket& outTicket) noexcept
{
    if (slot >= mEntries.GetSize() || deadline <= mLastTick)
    {
        return Status::InvalidConfiguration;
    }
    Entry& entry = mEntries[slot];
    if (entry.Sequence != 0)
    {
        return Status::InvalidPhase;
    }
    if (TryAdd(mLastSequence, uint64{1}, mLastSequence) == false)
    {
        return Status::IdentityExhausted;
    }
    entry = { .Sequence = mLastSequence, .Tick = deadline, .CanReceiveEvent = canReceiveEvent };
    siftUp(mScheduledCount++, slot);
    outTicket = {mOwner, entry.Sequence, slot};
    return Status::Success;
}

Status ActionWakeIndex::Reschedule(ActionWaitTicket ticket,
                                   uint64 deadline,
                                   bool canReceiveEvent,
                                   ActionWaitTicket& outTicket) noexcept
{
    if (deadline <= mLastTick)
    {
        return Status::InvalidConfiguration;
    }
    Entry* entryOrNull = findOrNull(ticket);
    if (entryOrNull == nullptr)
    {
        return Status::InvalidPhase;
    }
    if (TryAdd(mLastSequence, uint64{1}, mLastSequence) == false)
    {
        return Status::IdentityExhausted;
    }
    if (entryOrNull->IsCaptured == true)
    {
        --mUnconsumedCount;
    }
    else
    {
        removeScheduled(entryOrNull->Position);
    }
    *entryOrNull = { .Sequence = mLastSequence, .Tick = deadline, .CanReceiveEvent = canReceiveEvent };
    siftUp(mScheduledCount++, ticket.Slot);
    outTicket = {mOwner, entryOrNull->Sequence, ticket.Slot};
    return Status::Success;
}

bool ActionWakeIndex::Signal(ActionWaitTicket ticket) noexcept
{
    Entry* entryOrNull = findOrNull(ticket);
    uint64 nextTick = 0;
    if (entryOrNull == nullptr || entryOrNull->CanReceiveEvent == false || entryOrNull->IsCaptured == true ||
        entryOrNull->Reason == ActionWakeReason::Event || TryAdd(mLastTick, uint64{1}, nextTick) == false)
    {
        return false;
    }
    entryOrNull->Tick = nextTick;
    entryOrNull->Reason = ActionWakeReason::Event;
    siftUp(entryOrNull->Position, ticket.Slot);
    return true;
}

bool ActionWakeIndex::Cancel(ActionWaitTicket ticket) noexcept
{
    Entry* entryOrNull = findOrNull(ticket);
    if (entryOrNull == nullptr)
    {
        return false;
    }
    if (entryOrNull->IsCaptured == true)
    {
        --mUnconsumedCount;
    }
    else
    {
        removeScheduled(entryOrNull->Position);
    }
    *entryOrNull = {};
    return true;
}

Status ActionWakeIndex::Capture(uint64 tick, BorrowedView<const ActionWake>& outWakes) noexcept
{
    if (mOwner == 0 || mUnconsumedCount != 0 || tick <= mLastTick || tick - mLastTick != 1)
    {
        return Status::InvalidPhase;
    }
    mLastTick = tick;
    while (mScheduledCount != 0 && mEntries[mHeap[0]].Tick <= tick)
    {
        const usize slot = mHeap[0];
        Entry& entry = mEntries[slot];
        removeScheduled(0);
        entry.IsCaptured = true;
        mCaptured[mUnconsumedCount++] = {{mOwner, entry.Sequence, slot}, entry.Tick, entry.Reason};
    }
    outWakes = {mCaptured.GetData(), mUnconsumedCount};
    return Status::Success;
}

bool ActionWakeIndex::Consume(ActionWaitTicket ticket) noexcept
{
    Entry* entryOrNull = findOrNull(ticket);
    if (entryOrNull == nullptr || entryOrNull->IsCaptured == false)
    {
        return false;
    }
    *entryOrNull = {};
    --mUnconsumedCount;
    return true;
}

usize ActionWakeIndex::GetScheduledCount() const noexcept
{
    return mScheduledCount;
}

ActionWakeIndex::Entry* ActionWakeIndex::findOrNull(ActionWaitTicket ticket) noexcept
{
    if (ticket.Owner != mOwner || ticket.Sequence == 0 || ticket.Slot >= mEntries.GetSize() ||
        ticket.Sequence != mEntries[ticket.Slot].Sequence)
    {
        return nullptr;
    }
    return &mEntries[ticket.Slot];
}

bool ActionWakeIndex::isBefore(usize leftSlot, usize rightSlot) const noexcept
{
    const uint64 leftTick = mEntries[leftSlot].Tick;
    const uint64 rightTick = mEntries[rightSlot].Tick;
    return leftTick == rightTick ? leftSlot < rightSlot : leftTick < rightTick;
}

void ActionWakeIndex::setPosition(usize position, usize slot) noexcept
{
    mHeap[position] = slot;
    mEntries[slot].Position = position;
}

void ActionWakeIndex::siftUp(usize position, usize slot) noexcept
{
    while (position != 0)
    {
        const usize parent = (position - 1) / 2;
        if (isBefore(slot, mHeap[parent]) == false)
        {
            break;
        }
        setPosition(position, mHeap[parent]);
        position = parent;
    }
    setPosition(position, slot);
}

void ActionWakeIndex::siftDown(usize position, usize slot) noexcept
{
    while (position < mScheduledCount / 2)
    {
        const usize left = position * 2 + 1;
        const usize right = left + 1;
        const usize child = right < mScheduledCount && isBefore(mHeap[right], mHeap[left]) == true ? right : left;
        if (isBefore(mHeap[child], slot) == false)
        {
            break;
        }
        setPosition(position, mHeap[child]);
        position = child;
    }
    setPosition(position, slot);
}

void ActionWakeIndex::removeScheduled(usize position) noexcept
{
    const usize lastSlot = mHeap[--mScheduledCount];
    if (position == mScheduledCount)
    {
        return;
    }
    if (position != 0 && isBefore(lastSlot, mHeap[(position - 1) / 2]) == true)
    {
        siftUp(position, lastSlot);
    }
    else
    {
        siftDown(position, lastSlot);
    }
}
} // namespace ludus::gameplay::world
