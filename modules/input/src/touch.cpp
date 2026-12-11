#include <ludus/input/touch.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::input
{
using foundation::math::IsFinite;

void TouchReducer::RequestReset(uint64 generation) noexcept
{
    mGeneration = generation;
    mNative = {};
    mPendingCount = 0;
    mSuppressedCount = 0;
    mHasSuppressionOverflow = false;
    mShouldCancel = true;
}

void TouchReducer::recoverOverflow() noexcept
{
    ++mLoss;
    mPendingCount = 0;
    mShouldCancel = true;
    for (NativeContact& contact : mNative)
    {
        if (contact.Id != 0)
        {
            if (mSuppressedCount < mSuppressed.GetSize())
            {
                mSuppressed[mSuppressedCount++] = contact.Key;
            }
            else
            {
                mHasSuppressionOverflow = true;
            }
            contact = {};
        }
    }
}

bool TouchReducer::enqueue(const TouchEvent& event) noexcept
{
    if (event.Phase == TouchPhase::Moved)
    {
        for (usize index = mPendingCount; index > 0; --index)
        {
            const TouchEvent& previous = mPending[index - 1];
            if (previous.Id == event.Id)
            {
                if (previous.Phase == TouchPhase::Moved)
                {
                    mPending[index - 1] = event;
                    return true;
                }
                break;
            }
        }
    }
    if (mPendingCount == mPending.GetSize())
    {
        recoverOverflow();
        return false;
    }
    mPending[mPendingCount++] = event;
    return true;
}

TouchIngestStatus TouchReducer::reject(TouchIngestStatus status) noexcept
{
    ++mRejected;
    return status;
}

TouchIngestStatus TouchReducer::Ingest(const TouchRecord& record) noexcept
{
    if (mGeneration == 0 || record.SurfaceGeneration != mGeneration || IsFinite(record.PositionPixel.X) == false ||
        IsFinite(record.PositionPixel.Y) == false || record.Phase > TouchPhase::Cancelled ||
        record.Kind > ContactKind::Stylus)
    {
        return reject(TouchIngestStatus::RejectedInvalid);
    }

    const bool isTerminal = record.Phase == TouchPhase::Ended || record.Phase == TouchPhase::Cancelled;
    for (usize index = 0; index < mSuppressedCount; ++index)
    {
        if (mSuppressed[index] == record.NativeContactKey)
        {
            if (isTerminal == true)
            {
                mSuppressed[index] = mSuppressed[--mSuppressedCount];
            }
            return reject(TouchIngestStatus::RejectedCapacity);
        }
    }

    NativeContact* contactOrNull = nullptr;
    NativeContact* freeOrNull = nullptr;
    for (NativeContact& contact : mNative)
    {
        if (contact.Id != 0 && contact.Key == record.NativeContactKey)
        {
            contactOrNull = &contact;
            break;
        }
        if (contact.Id == 0 && freeOrNull == nullptr)
        {
            freeOrNull = &contact;
        }
    }

    if (record.Phase == TouchPhase::Began)
    {
        if (contactOrNull == nullptr)
        {
            if (mHasSuppressionOverflow == true)
            {
                return reject(TouchIngestStatus::RejectedCapacity);
            }
            if (freeOrNull == nullptr)
            {
                if (mSuppressedCount < mSuppressed.GetSize())
                {
                    mSuppressed[mSuppressedCount++] = record.NativeContactKey;
                }
                else
                {
                    mHasSuppressionOverflow = true;
                }
                return reject(TouchIngestStatus::RejectedCapacity);
            }
            contactOrNull = freeOrNull;
        }
        else if (enqueue({contactOrNull->Id,
                          TouchPhase::Cancelled,
                          contactOrNull->Kind,
                          record.PositionPixel,
                          contactOrNull->StartPixel,
                          record.Source,
                          record.HasNativeTime,
                          record.NativeTimeNanoseconds}) == false)
        {
            return TouchIngestStatus::RecoveredWithLoss;
        }

        TouchId nextId = 0;
        if (foundation::TryAdd(mLastId, TouchId{1}, nextId) == false)
        {
            RequestReset(0);
            return TouchIngestStatus::IdExhausted;
        }
        mLastId = nextId;
        *contactOrNull = {record.NativeContactKey, nextId, record.Kind, record.PositionPixel};
    }
    else if (contactOrNull == nullptr)
    {
        return reject(TouchIngestStatus::RejectedInvalid);
    }

    const TouchEvent event
    {
        .Id = contactOrNull->Id,
        .Phase = record.Phase,
        .Kind = contactOrNull->Kind,
        .PositionPixel = record.PositionPixel,
        .StartPixel = contactOrNull->StartPixel,
        .Source = record.Source,
        .HasNativeTime = record.HasNativeTime,
        .NativeTimeNanoseconds = record.NativeTimeNanoseconds,
    };
    // The physical end still happened even if the queue cannot carry it.
    if (isTerminal == true)
    {
        *contactOrNull = {};
    }
    return enqueue(event) == true ? TouchIngestStatus::Accepted : TouchIngestStatus::RecoveredWithLoss;
}

void TouchReducer::apply(const TouchEvent& event) noexcept
{
    mEvents[mEventCount++] = event;
    if (event.Phase == TouchPhase::Began)
    {
        mContacts[mContactCount++] =
            {event.Id, event.Kind, event.PositionPixel, event.StartPixel, true, true, false, false};
        return;
    }

    for (usize index = 0; index < mContactCount; ++index)
    {
        TouchState& contact = mContacts[index];
        if (contact.Id == event.Id)
        {
            contact.PositionPixel = event.PositionPixel;
            if (event.Phase == TouchPhase::Ended || event.Phase == TouchPhase::Cancelled)
            {
                contact.IsDown = false;
                contact.HasEnded = event.Phase == TouchPhase::Ended;
                contact.HasCancelled = event.Phase == TouchPhase::Cancelled;
            }
            return;
        }
    }
}

bool TouchReducer::ConsumeStep(uint64 stepId) noexcept
{
    if (stepId <= mLastStep)
    {
        return false;
    }
    mLastStep = stepId;
    mEventCount = 0;
    usize heldCount = 0;
    for (usize index = 0; index < mContactCount; ++index)
    {
        TouchState contact = mContacts[index];
        if (contact.IsDown == true)
        {
            contact.HasBegun = false;
            mContacts[heldCount++] = contact;
        }
    }
    mContactCount = heldCount;

    if (mShouldCancel == true)
    {
        for (usize index = 0; index < heldCount; ++index)
        {
            const TouchState& contact = mContacts[index];
            apply({contact.Id, TouchPhase::Cancelled, contact.Kind, contact.PositionPixel, contact.StartPixel});
        }
        mShouldCancel = false;
    }
    for (usize index = 0; index < mPendingCount; ++index)
    {
        apply(mPending[index]);
    }
    mPendingCount = 0;
    return true;
}

BorrowedView<const TouchEvent> TouchReducer::GetEvents() const noexcept
{
    return {mEvents.GetData(), mEventCount};
}

BorrowedView<const TouchState> TouchReducer::GetContacts() const noexcept
{
    return {mContacts.GetData(), mContactCount};
}

uint64 TouchReducer::GetRejectedCount() const noexcept
{
    return mRejected;
}

uint64 TouchReducer::GetLossCount() const noexcept
{
    return mLoss;
}
} // namespace ludus::input
