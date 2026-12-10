#include "internal/session_inspector.hpp"

namespace ludus::network
{
void SessionInspector::Record(const InspectionRecord& record) noexcept
{
    mRecords[(mHead + mCount) % SESSION_INSPECTION_CAPACITY] = record;
    if (mCount == SESSION_INSPECTION_CAPACITY)
    {
        mHead = (mHead + 1) % SESSION_INSPECTION_CAPACITY;
        ++mOverwritten;
        return;
    }
    ++mCount;
}

bool SessionInspector::Read(usize index, InspectionRecord& outRecord) const noexcept
{
    if (index >= mCount)
    {
        return false;
    }
    outRecord = mRecords[(mHead + index) % SESSION_INSPECTION_CAPACITY];
    return true;
}

usize SessionInspector::GetCount() const noexcept
{
    return mCount;
}

uint64 SessionInspector::GetOverwrittenCount() const noexcept
{
    return mOverwritten;
}

void SessionInspector::Reset() noexcept
{
    mHead = 0;
    mCount = 0;
    mOverwritten = 0;
}
} // namespace ludus::network
