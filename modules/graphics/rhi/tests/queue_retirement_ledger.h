#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/graph.h>

// R15b independent retirement ledger (docs/architecture/rhi-gdi.md#schedule-comparison-for-r15).
//
// Thanks to Tayfun Elmas, Serdar Tasiran and Shaz Qadeer, "VYRD: Verifying Concurrent Programs by
// Runtime Refinement-Violation Detection", PLDI '05, pp. 27-37, section 2
// (https://www.microsoft.com/en-us/research/wp-content/uploads/2016/12/pldi05.vyrd_.pdf): view
// refinement compares a selected intermediate view, not only the externally visible result. The
// ledger is that view for backing retirement. It is kept apart from the RHI's own lifetime
// accounting: a test records owner-observed submit, completion and cancellation boundaries, then
// compares the implementation's reuse eligibility with the ledger after each completion arrives.
// Final pixels or bytes can match while an intermediate state let a backing be reused too early.
namespace ludus::graphics::rhi::testing
{
/// Backings and submissions one ledger tracks.
inline constexpr foundation::usize LEDGER_BACKING_CAPACITY = 8;
inline constexpr foundation::usize LEDGER_SUBMISSION_CAPACITY = 16;
/// Identity of one admitted submission; LEDGER_SUBMISSION_CAPACITY when admission failed.
using LedgerSubmission = foundation::usize;
/// Index of a queue in ledger arrays.
[[nodiscard]] constexpr foundation::usize GetLedgerQueue(GraphQueue queue) noexcept
{
    return static_cast<foundation::usize>(queue);
}

/// Which admitted submissions can still access each logical backing.
class RetirementLedger final
{
public:
    /// Track a logical backing; returns its identity, or LEDGER_BACKING_CAPACITY when full.
    foundation::usize AddBacking() noexcept
    {
        return mBackingCount < LEDGER_BACKING_CAPACITY ? mBackingCount++ : LEDGER_BACKING_CAPACITY;
    }
    /// Admit a submission that can access backing on the queues marked true, before it is submitted.
    LedgerSubmission Admit(foundation::usize backing, bool isDirectUse, bool isAsyncComputeUse) noexcept
    {
        if (backing >= mBackingCount || mSubmissionCount == LEDGER_SUBMISSION_CAPACITY)
        {
            return LEDGER_SUBMISSION_CAPACITY;
        }
        Access& access = mAccesses[mSubmissionCount];
        access = {};
        access.Backing = backing;
        access.IsPending[GetLedgerQueue(GraphQueue::Direct)] = isDirectUse;
        access.IsPending[GetLedgerQueue(GraphQueue::AsyncCompute)] = isAsyncComputeUse;
        return mSubmissionCount++;
    }
    /// The owner submitted the admitted work.
    void Submit(LedgerSubmission submission) noexcept
    {
        if (submission < mSubmissionCount)
        {
            mAccesses[submission].IsSubmitted = true;
        }
    }
    /// The owner observed completion of the submission's work on queue.
    void Complete(LedgerSubmission submission, GraphQueue queue) noexcept
    {
        if (submission < mSubmissionCount)
        {
            mAccesses[submission].IsPending[GetLedgerQueue(queue)] = false;
        }
    }
    /// The owner cancelled the submission before it was submitted; it never accesses its backing.
    void Cancel(LedgerSubmission submission) noexcept
    {
        if (submission < mSubmissionCount && mAccesses[submission].IsSubmitted == false)
        {
            mAccesses[submission].IsPending = {};
        }
    }
    /// No admitted submission can still access backing on any queue.
    [[nodiscard]] bool IsReusable(foundation::usize backing) const noexcept
    {
        for (foundation::usize i = 0; i < mSubmissionCount; ++i)
        {
            const Access& access = mAccesses[i];
            if (access.Backing == backing && (access.IsPending[GetLedgerQueue(GraphQueue::Direct)] == true ||
                                              access.IsPending[GetLedgerQueue(GraphQueue::AsyncCompute)] == true))
            {
                return false;
            }
        }
        return true;
    }
    /// Compare the implementation's eligibility for backing with the ledger. Reuse the ledger does
    /// not permit is a violation; withheld reuse is conservative and counted separately.
    /// @return False on a violation.
    bool Observe(foundation::usize backing, bool isImplementationReusable) noexcept
    {
        ++mObservationCount;
        const bool isReusable = IsReusable(backing);
        if (isImplementationReusable == true && isReusable == false)
        {
            ++mViolationCount;
            return false;
        }
        if (isImplementationReusable == false && isReusable == true)
        {
            ++mWithheldCount;
        }
        return true;
    }
    /// Observations that allowed reuse while a qualifying completion was still missing.
    [[nodiscard]] foundation::uint32 GetViolationCount() const noexcept
    {
        return mViolationCount;
    }
    /// Observations that withheld reuse the ledger already permitted.
    [[nodiscard]] foundation::uint32 GetWithheldCount() const noexcept
    {
        return mWithheldCount;
    }
    [[nodiscard]] foundation::uint32 GetObservationCount() const noexcept
    {
        return mObservationCount;
    }

private:
    struct Access final
    {
        foundation::usize Backing = 0;
        bool IsSubmitted = false;
        /// Indexed by GraphQueue.
        foundation::StaticArray<bool, 2> IsPending{};
    };
    foundation::StaticArray<Access, LEDGER_SUBMISSION_CAPACITY> mAccesses{};
    foundation::usize mBackingCount = 0;
    foundation::usize mSubmissionCount = 0;
    foundation::uint32 mObservationCount = 0;
    foundation::uint32 mViolationCount = 0;
    foundation::uint32 mWithheldCount = 0;
};
} // namespace ludus::graphics::rhi::testing
