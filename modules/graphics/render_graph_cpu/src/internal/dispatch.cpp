#include "dispatch.hpp"

#include <ludus/foundation/base/core.h>

#include "texture_view.hpp"

#include <atomic>

namespace ludus::graphics::render_graph_cpu::internal
{
using content::render_graph_format::CpuGroupRange;
using foundation::uint32;
using foundation::uint64;
using foundation::threading::JobGraph;
using foundation::threading::JobHandle;
using foundation::threading::JobOutcome;
using foundation::threading::JobStatus;
using foundation::threading::JobSystem;

namespace
{
constexpr uint64 NO_FAILURE = static_cast<uint64>(-1);

/// Splits a group range into runs along the first axis, numbered in ascending z, y, x order.
struct RangePartition final
{
    CpuGroupRange Groups;
    uint32 GroupsPerRange = 1;
    uint64 RowRangeCount = 0;
    uint64 RowCount = 0;

    RangePartition(const CpuGroupRange& groups, uint32 groupsPerRange) noexcept
        : Groups(groups), GroupsPerRange(groupsPerRange),
          RowRangeCount((uint64{groups.End[0]} - groups.Start[0] + groupsPerRange - 1U) / groupsPerRange),
          RowCount(uint64{groups.End[1] - groups.Start[1]})
    {
    }

    [[nodiscard]] uint64 GetRangeCount() const noexcept
    {
        return RowRangeCount * RowCount * (Groups.End[2] - Groups.Start[2]);
    }

    [[nodiscard]] CpuGroupRange GetRange(uint64 index) const noexcept
    {
        const uint64 row = index / RowRangeCount;
        CpuGroupRange range;
        range.Start[0] = Groups.Start[0] + static_cast<uint32>(index % RowRangeCount) * GroupsPerRange;
        range.Start[1] = Groups.Start[1] + static_cast<uint32>(row % RowCount);
        range.Start[2] = Groups.Start[2] + static_cast<uint32>(row / RowCount);
        const uint32 remaining = Groups.End[0] - range.Start[0];
        range.End[0] = range.Start[0] + (remaining < GroupsPerRange ? remaining : GroupsPerRange);
        range.End[1] = range.Start[1] + 1U;
        range.End[2] = range.Start[2] + 1U;
        return range;
    }
};

struct DispatchState final
{
    const DispatchDescription& Description;
    const RangePartition& Partition;
    uint64 RangeCount = 0;
    std::atomic<uint64> NextRange{0};
    /// Twice the lowest failed range, plus one when it only used an unsupported operation.
    std::atomic<uint64> LowestFailure{NO_FAILURE};
    std::atomic<bool> ShouldStop{false};
    std::atomic<bool> IsCancelled{false};
    std::atomic<uint64> CompletedGroupCount{0};
    std::atomic<uint64> CompletedRangeCount{0};
    std::atomic<uint64> AccessFailureCount{0};
    std::atomic<uint64> UnsupportedOperationCount{0};
    std::atomic<uint64> OutsideTexelCount{0};
};

void RecordFailure(DispatchState& inoutState, uint64 failure) noexcept
{
    uint64 lowest = inoutState.LowestFailure.load(std::memory_order_relaxed);
    while (failure < lowest &&
           inoutState.LowestFailure.compare_exchange_weak(lowest, failure, std::memory_order_relaxed) == false)
    {
    }
    inoutState.ShouldStop.store(true, std::memory_order_relaxed);
}

[[nodiscard]] bool IsCancellationRequested(const CpuCancellation& cancellation) noexcept
{
    return cancellation.IsRequestedOrNull != nullptr &&
           cancellation.IsRequestedOrNull(cancellation.ContextOrNull) == true;
}

/// Claim and run ranges until none remain. Ranges are claimed in ascending order and a claimed range always runs, so
/// every range below a failed one runs too and the lowest failure does not depend on the schedule.
void RunRanges(DispatchState& inoutState) noexcept
{
    const DispatchDescription& description = inoutState.Description;
    // Drop records that an unrelated use of the same kernel left on this thread.
    static_cast<void>(description.EntryPoints.TakeAccessFailuresOrNull());
    static_cast<void>(TakeTextureEvents());
    while (inoutState.ShouldStop.load(std::memory_order_relaxed) == false)
    {
        if (IsCancellationRequested(description.Cancellation) == true)
        {
            inoutState.IsCancelled.store(true, std::memory_order_relaxed);
            inoutState.ShouldStop.store(true, std::memory_order_relaxed);
            return;
        }
        const uint64 index = inoutState.NextRange.fetch_add(1, std::memory_order_relaxed);
        if (index >= inoutState.RangeCount)
        {
            return;
        }
        CpuGroupRange range = inoutState.Partition.GetRange(index);
        const uint32 groupCount = range.End[0] - range.Start[0];
        description.EntryPoints.MainOrNull(&range, nullptr, description.GlobalsOrNull);
        const uint32 accessFailureCount = description.EntryPoints.TakeAccessFailuresOrNull();
        const TextureEvents events = TakeTextureEvents();
        inoutState.CompletedGroupCount.fetch_add(groupCount, std::memory_order_relaxed);
        inoutState.CompletedRangeCount.fetch_add(1, std::memory_order_relaxed);
        if (events.OutsideTexelCount != 0)
        {
            inoutState.OutsideTexelCount.fetch_add(events.OutsideTexelCount, std::memory_order_relaxed);
        }
        if (accessFailureCount != 0 || events.UnsupportedOperationCount != 0)
        {
            inoutState.AccessFailureCount.fetch_add(accessFailureCount, std::memory_order_relaxed);
            inoutState.UnsupportedOperationCount.fetch_add(events.UnsupportedOperationCount, std::memory_order_relaxed);
            RecordFailure(inoutState, index * 2U + (accessFailureCount == 0 ? 1U : 0U));
        }
    }
}

[[nodiscard]] JobOutcome RunRangesJob(void* context) noexcept
{
    RunRanges(*static_cast<DispatchState*>(context));
    return JobOutcome::Succeeded;
}

[[nodiscard]] CpuGraphStatus
RunJobs(DispatchState& inoutState, JobGraph& inoutJobGraph, JobSystem& inoutJobSystem, uint32 jobCount) noexcept
{
    bool isBuilt = inoutJobGraph.Reset() == JobStatus::Ok;
    for (uint32 index = 0; index < jobCount; ++index)
    {
        JobHandle handle;
        isBuilt = isBuilt == true && inoutJobGraph.Add(RunRangesJob, &inoutState, handle) == JobStatus::Ok;
    }
    if (isBuilt == false || inoutJobGraph.Seal() != JobStatus::Ok ||
        inoutJobSystem.Submit(inoutJobGraph) != JobStatus::Ok)
    {
        return CpuGraphStatus::JobSystemUnavailable;
    }
    JobOutcome outcome = JobOutcome::Pending;
    const JobStatus status = inoutJobSystem.Wait(outcome, true);
    // Returning while a worker can still reach the dispatch would break every storage lease.
    LUDUS_REQUIRE(status == JobStatus::Ok, "A submitted CPU dispatch could not be joined");
    // Only a concurrent JobSystem::Cancel can stop these callbacks from succeeding.
    return outcome == JobOutcome::Succeeded ? CpuGraphStatus::Success : CpuGraphStatus::Cancelled;
}
} // namespace

CpuGraphStatus RunDispatch(const DispatchDescription& description,
                           JobGraph& inoutJobGraph,
                           JobSystem* jobSystemOrNull,
                           CpuExecutionReport& inoutReport) noexcept
{
    const RangePartition partition(description.Groups, description.GroupsPerRange);
    DispatchState state{ .Description = description, .Partition = partition, .RangeCount = partition.GetRangeCount() };
    uint32 jobCount = 1;
    CpuGraphStatus status = CpuGraphStatus::Success;
    if (jobSystemOrNull == nullptr)
    {
        RunRanges(state);
    }
    else
    {
        // The calling thread helps while it waits, so it counts as one more worker.
        const uint32 workerCount = jobSystemOrNull->GetWorkerCount();
        jobCount = workerCount < MAX_DISPATCH_JOBS ? workerCount + 1U : MAX_DISPATCH_JOBS;
        jobCount = state.RangeCount < jobCount ? static_cast<uint32>(state.RangeCount) : jobCount;
        status = RunJobs(state, inoutJobGraph, *jobSystemOrNull, jobCount);
    }
    inoutReport.CompletedGroupCount += state.CompletedGroupCount.load(std::memory_order_relaxed);
    inoutReport.RangeCount += state.CompletedRangeCount.load(std::memory_order_relaxed);
    inoutReport.AccessFailureCount += state.AccessFailureCount.load(std::memory_order_relaxed);
    inoutReport.UnsupportedOperationCount += state.UnsupportedOperationCount.load(std::memory_order_relaxed);
    inoutReport.OutsideTexelCount += state.OutsideTexelCount.load(std::memory_order_relaxed);
    if (status != CpuGraphStatus::JobSystemUnavailable && jobCount > inoutReport.MaxJobCount)
    {
        inoutReport.MaxJobCount = jobCount;
    }
    const uint64 failure = state.LowestFailure.load(std::memory_order_relaxed);
    if (failure != NO_FAILURE)
    {
        inoutReport.FailedGroups = partition.GetRange(failure / 2U);
        return failure % 2U == 0 ? CpuGraphStatus::AccessViolation : CpuGraphStatus::UnsupportedOperation;
    }
    return state.IsCancelled.load(std::memory_order_relaxed) == true ? CpuGraphStatus::Cancelled : status;
}
} // namespace ludus::graphics::render_graph_cpu::internal
