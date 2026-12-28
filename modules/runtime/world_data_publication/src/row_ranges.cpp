#include "internal/row_ranges.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::runtime::world_data::internal
{
namespace
{
using Storage = foundation::StaticArray<WorldDataRange, MAX_ROW_RANGES>;

[[nodiscard]] usize GetEnd(const WorldDataRange& range) noexcept
{
    return range.First + range.Count;
}

[[nodiscard]] bool AreAscending(BorrowedView<const WorldDataRange> ranges) noexcept
{
    usize previousFirst = 0;
    for (const WorldDataRange& range : ranges)
    {
        if (range.First < previousFirst || range.Count > ~usize{0} - range.First)
        {
            return false;
        }
        previousFirst = range.First;
    }
    return ranges.IsValid();
}

/// Merge two ascending lists, joining ranges at most `gap` rows apart. False when the result does not fit.
[[nodiscard]] bool TryMerge(BorrowedView<const WorldDataRange> left,
                            BorrowedView<const WorldDataRange> right,
                            usize gap,
                            Storage& outRanges,
                            usize& outCount) noexcept
{
    usize leftIndex = 0;
    usize rightIndex = 0;
    outCount = 0;
    while (leftIndex < left.GetSize() || rightIndex < right.GetSize())
    {
        const bool isLeft = rightIndex == right.GetSize() ||
                            (leftIndex < left.GetSize() && left[leftIndex].First <= right[rightIndex].First);
        const WorldDataRange next = isLeft == true ? left[leftIndex++] : right[rightIndex++];
        if (next.Count == 0)
        {
            continue;
        }
        if (outCount != 0)
        {
            WorldDataRange& last = outRanges[outCount - 1];
            if (next.First <= GetEnd(last) || next.First - GetEnd(last) <= gap)
            {
                const usize end = GetEnd(next) > GetEnd(last) ? GetEnd(next) : GetEnd(last);
                last.Count = end - last.First;
                continue;
            }
        }
        if (outCount == MAX_ROW_RANGES)
        {
            return false;
        }
        outRanges[outCount++] = next;
    }
    return true;
}
} // namespace

void RowRanges::Clear() noexcept
{
    mCount = 0;
    mIsAll = false;
}

void RowRanges::SetAll() noexcept
{
    mCount = 0;
    mIsAll = true;
}

void RowRanges::Add(BorrowedView<const WorldDataRange> ranges) noexcept
{
    if (mIsAll == true || ranges.IsEmpty() == true)
    {
        return;
    }
    if (AreAscending(ranges) == false)
    {
        SetAll();
        return;
    }
    Storage merged{};
    usize count = 0;
    usize gap = 0;
    // The gap doubles, so the last pass joins everything after at most one pass per bit.
    while (TryMerge(GetRanges(), ranges, gap, merged, count) == false)
    {
        gap = gap * 2 + 1;
    }
    mRanges = merged;
    mCount = count;
}

void RowRanges::Add(const RowRanges& other) noexcept
{
    if (other.mIsAll == true)
    {
        SetAll();
        return;
    }
    Add(other.GetRanges());
}
} // namespace ludus::runtime::world_data::internal
