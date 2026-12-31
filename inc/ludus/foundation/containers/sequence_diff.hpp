#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <type_traits>

// Thanks to Eugene W. Myers, "An O(ND) Difference Algorithm and Its Variations",
// Algorithmica 1(2), 1986, pp. 251-266, DOI 10.1007/BF01840446: forward greedy
// shortest-edit-script search over the differing middle slice after stripping
// matching prefix and suffix spans. Snapshots store only the active parity
// diagonals per edit distance, keeping small edits near zero allocation.
namespace ludus::foundation
{
/// Default upper bound on edit distance explored by ComputeSequenceDiff.
inline constexpr usize DEFAULT_MAX_SEQUENCE_DIFF_EDITS = 1024;

/// A contiguous edit hunk transforming `before[BeforeStart, BeforeStart + BeforeCount)`
/// into `after[AfterStart, AfterStart + AfterCount)`.
/// @note Added hunks have `BeforeCount == 0` and `AfterCount > 0`.
/// Deleted hunks have `BeforeCount > 0` and `AfterCount == 0`.
/// Modified hunks have both counts greater than zero.
struct SequenceDiffHunk final
{
    usize BeforeStart = 0; ///< Zero-based starting index in the original sequence.
    usize BeforeCount = 0; ///< Number of elements removed or replaced from the original sequence.
    usize AfterStart = 0;  ///< Zero-based starting index in the updated sequence.
    usize AfterCount = 0;  ///< Number of elements inserted or replacing in the updated sequence.

    /// Exact structural equality for testing and deduplication.
    [[nodiscard]] bool operator==(const SequenceDiffHunk& other) const noexcept = default;
};

/// Outcome of ComputeSequenceDiff.
enum class SequenceDiffStatus : uint8
{
    /// `outHunks` contains the ascending, non-overlapping edit hunks.
    Ok,
    /// A borrowed input view was invalid (null data with nonzero size). `outHunks` is unchanged.
    InvalidInput,
    /// The shortest edit script exceeded `maxEditDistance`. `outHunks` is unchanged.
    LimitExceeded,
    /// Internal scratch or output allocation failed. `outHunks` is unchanged.
    AllocationFailed,
};

namespace detail
{
struct SequenceDiffStep final
{
    usize BeforeIndex = 0;
    usize AfterIndex = 0;
    bool IsInsert = false;
};

[[nodiscard]] inline bool AppendDiffStep(Array<SequenceDiffHunk>& inoutReversed, const SequenceDiffStep& step)
{
    if (inoutReversed.IsEmpty() == false)
    {
        SequenceDiffHunk& last = inoutReversed[inoutReversed.GetSize() - 1];
        if (step.IsInsert == true)
        {
            const bool isTouchingEnd = (step.BeforeIndex == last.BeforeStart && step.AfterIndex + 1 == last.AfterStart);
            if (isTouchingEnd == true)
            {
                last.AfterStart = step.AfterIndex;
                last.AfterCount += 1;
                return true;
            }
        }
        else
        {
            const bool isTouchingEnd = (step.BeforeIndex + 1 == last.BeforeStart && step.AfterIndex == last.AfterStart);
            if (isTouchingEnd == true)
            {
                last.BeforeStart = step.BeforeIndex;
                last.BeforeCount += 1;
                return true;
            }
        }
    }
    const SequenceDiffHunk hunk =
    {
        .BeforeStart = step.BeforeIndex,
        .BeforeCount = step.IsInsert == true ? usize{0} : usize{1},
        .AfterStart = step.AfterIndex,
        .AfterCount = step.IsInsert == true ? usize{1} : usize{0},
    };
    return inoutReversed.TryAdd(hunk);
}

struct ParityTracePosition final
{
    usize Distance = 0;
    isize Diagonal = 0;
};

[[nodiscard]] inline usize GetParityTraceOffset(const ParityTracePosition& position) noexcept
{
    const usize diagonalIndex = static_cast<usize>(position.Diagonal + static_cast<isize>(position.Distance)) / 2;
    return position.Distance * (position.Distance + 1) / 2 + diagonalIndex;
}
} // namespace detail

/// Default element equality predicate for ComputeSequenceDiff.
struct SequenceDiffEqual final
{
    /// Returns true when `left == right`.
    template <typename T>
    [[nodiscard]] constexpr bool operator()(const T& left, const T& right) const noexcept
    {
        return left == right;
    }
};

/// Compute contiguous Myers diff hunks transforming `before` into `after`.
/// @param before Original sequence; may be empty with a null data pointer.
/// @param after Updated sequence; may be empty with a null data pointer.
/// @param outHunks Receives ascending, non-overlapping hunks on Success; unchanged on failure.
/// @param equal Nonthrowing equality predicate comparing one element of `before` with one of `after`.
/// @param maxEditDistance Maximum shortest-edit-script distance explored before returning LimitExceeded.
/// @return Status describing success or the preserved-output failure reason.
/// @note Exception-free; all scratch buffers grow through fallible Array allocations.
template <typename T, typename Equal = SequenceDiffEqual>
[[nodiscard]] SequenceDiffStatus ComputeSequenceDiff(BorrowedView<const T> before,
                                                     BorrowedView<const T> after,
                                                     Array<SequenceDiffHunk>& outHunks,
                                                     const Equal& equal = {},
                                                     usize maxEditDistance = DEFAULT_MAX_SEQUENCE_DIFF_EDITS)
{
    static_assert(std::is_nothrow_invocable_r_v<bool, const Equal&, const T&, const T&>);
    if (before.IsValid() == false || after.IsValid() == false)
    {
        return SequenceDiffStatus::InvalidInput;
    }
    const usize beforeTotal = before.GetSize();
    const usize afterTotal = after.GetSize();
    const usize sharedLimit = beforeTotal < afterTotal ? beforeTotal : afterTotal;
    usize prefix = 0;
    while (prefix < sharedLimit && equal(before[prefix], after[prefix]) == true)
    {
        ++prefix;
    }
    usize beforeEnd = beforeTotal;
    usize afterEnd = afterTotal;
    while (beforeEnd > prefix && afterEnd > prefix && equal(before[beforeEnd - 1], after[afterEnd - 1]) == true)
    {
        --beforeEnd;
        --afterEnd;
    }
    const usize middleBefore = beforeEnd - prefix;
    const usize middleAfter = afterEnd - prefix;
    if (middleBefore == 0 && middleAfter == 0)
    {
        outHunks.Clear();
        return SequenceDiffStatus::Ok;
    }
    if (middleBefore == 0 || middleAfter == 0)
    {
        Array<SequenceDiffHunk> single;
        const SequenceDiffHunk hunk =
        {
            .BeforeStart = prefix,
            .BeforeCount = middleBefore,
            .AfterStart = prefix,
            .AfterCount = middleAfter,
        };
        if (single.TryAdd(hunk) == false)
        {
            return SequenceDiffStatus::AllocationFailed;
        }
        outHunks = static_cast<Array<SequenceDiffHunk>&&>(single);
        return SequenceDiffStatus::Ok;
    }
    const usize totalLength = middleBefore + middleAfter;
    const usize distanceBound = totalLength < maxEditDistance ? totalLength : maxEditDistance;
    constexpr usize MAX_ISIZE_INDEX = static_cast<usize>(-1) >> 1;
    if (middleBefore > MAX_ISIZE_INDEX || middleAfter > MAX_ISIZE_INDEX || distanceBound > MAX_ISIZE_INDEX / 2)
    {
        return SequenceDiffStatus::LimitExceeded;
    }
    const isize signedBefore = static_cast<isize>(middleBefore);
    const isize signedAfter = static_cast<isize>(middleAfter);
    const isize diagonalOffset = static_cast<isize>(distanceBound);
    // Frontier stores the furthest x reached on diagonal k at index k + diagonalOffset.
    Array<isize> frontier;
    if (frontier.TryResize(distanceBound * 2 + 2, 0) == false)
    {
        return SequenceDiffStatus::AllocationFailed;
    }
    Array<isize> trace;
    bool isFound = false;
    usize foundDistance = 0;
    for (usize distance = 0; distance <= distanceBound; ++distance)
    {
        const isize signedDistance = static_cast<isize>(distance);
        // Reserve this distance's active parity band (distance + 1 entries).
        constexpr usize INITIAL_TRACE_CAPACITY = 64;
        const usize neededTrace = (distance + 1) * (distance + 2) / 2;
        if (neededTrace > trace.GetCapacity())
        {
            const usize grown = trace.GetCapacity() == 0 ? INITIAL_TRACE_CAPACITY : trace.GetCapacity() * 2;
            const usize targetCapacity = grown > neededTrace ? grown : neededTrace;
            if (trace.TryEnsureCapacity(targetCapacity) == false)
            {
                return SequenceDiffStatus::AllocationFailed;
            }
        }
        if (trace.TryResize(neededTrace) == false)
        {
            return SequenceDiffStatus::AllocationFailed;
        }
        for (isize diagonal = -signedDistance; diagonal <= signedDistance; diagonal += 2)
        {
            isize x = 0;
            if (distance == 0)
            {
                x = 0;
            }
            else if (diagonal == -signedDistance ||
                     (diagonal != signedDistance && frontier[static_cast<usize>(diagonal - 1 + diagonalOffset)] <
                                                        frontier[static_cast<usize>(diagonal + 1 + diagonalOffset)]))
            {
                x = frontier[static_cast<usize>(diagonal + 1 + diagonalOffset)];
            }
            else
            {
                x = frontier[static_cast<usize>(diagonal - 1 + diagonalOffset)] + 1;
            }
            isize y = x - diagonal;
            while (x < signedBefore && y < signedAfter &&
                   equal(before[prefix + static_cast<usize>(x)], after[prefix + static_cast<usize>(y)]) == true)
            {
                ++x;
                ++y;
            }
            frontier[static_cast<usize>(diagonal + diagonalOffset)] = x;
            trace[detail::GetParityTraceOffset({ .Distance = distance, .Diagonal = diagonal })] = x;
            if (x >= signedBefore && y >= signedAfter)
            {
                isFound = true;
                foundDistance = distance;
                break;
            }
        }
        if (isFound == true)
        {
            break;
        }
    }
    if (isFound == false)
    {
        return SequenceDiffStatus::LimitExceeded;
    }
    Array<SequenceDiffHunk> reversed;
    isize x = signedBefore;
    isize y = signedAfter;
    for (usize distance = foundDistance; distance > 0; --distance)
    {
        const isize signedDistance = static_cast<isize>(distance);
        const isize diagonal = x - y;
        const usize previousDistance = distance - 1;
        bool isInsert = false;
        if (diagonal == -signedDistance)
        {
            isInsert = true;
        }
        else if (diagonal == signedDistance)
        {
            isInsert = false;
        }
        else
        {
            const isize downValue =
                trace[detail::GetParityTraceOffset({ .Distance = previousDistance, .Diagonal = diagonal + 1 })];
            const isize rightValue =
                trace[detail::GetParityTraceOffset({ .Distance = previousDistance, .Diagonal = diagonal - 1 })];
            isInsert = rightValue < downValue;
        }
        const isize previousDiagonal = isInsert == true ? diagonal + 1 : diagonal - 1;
        const isize previousX =
            trace[detail::GetParityTraceOffset({ .Distance = previousDistance, .Diagonal = previousDiagonal })];
        const isize previousY = previousX - previousDiagonal;
        while (x > previousX && y > previousY)
        {
            --x;
            --y;
        }
        const detail::SequenceDiffStep step =
        {
            .BeforeIndex = prefix + static_cast<usize>(previousX),
            .AfterIndex = prefix + static_cast<usize>(previousY),
            .IsInsert = isInsert,
        };
        if (detail::AppendDiffStep(reversed, step) == false)
        {
            return SequenceDiffStatus::AllocationFailed;
        }
        x = previousX;
        y = previousY;
    }
    Array<SequenceDiffHunk> ordered;
    if (ordered.TryEnsureCapacity(reversed.GetSize()) == false)
    {
        return SequenceDiffStatus::AllocationFailed;
    }
    for (usize index = reversed.GetSize(); index > 0; --index)
    {
        if (ordered.TryAdd(reversed[index - 1]) == false)
        {
            return SequenceDiffStatus::AllocationFailed;
        }
    }
    outHunks = static_cast<Array<SequenceDiffHunk>&&>(ordered);
    return SequenceDiffStatus::Ok;
}
} // namespace ludus::foundation
