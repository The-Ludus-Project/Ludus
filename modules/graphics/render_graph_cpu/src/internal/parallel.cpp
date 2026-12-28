#include "parallel.hpp"

#include <ludus/foundation/base/core.h>

#include <atomic>

namespace ludus::graphics::render_graph_cpu::internal
{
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

struct ParallelState final
{
    const ParallelWork& Work;
    std::atomic<uint64> NextItem{0};
    std::atomic<uint32> NextWorker{0};
    /// Twice the lowest failed item, plus one when it only used an unsupported operation.
    std::atomic<uint64> LowestFailure{NO_FAILURE};
    std::atomic<uint64> CompletedItemCount{0};
    std::atomic<bool> ShouldStop{false};
    std::atomic<bool> IsCancelled{false};
};

void RecordFailure(ParallelState& inoutState, uint64 failure) noexcept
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

/// Claim and run items until none remain. Items are claimed in ascending order and a claimed item always runs, so
/// every item below a failed one runs too and the lowest failure does not depend on the schedule.
void RunItems(ParallelState& inoutState) noexcept
{
    const ParallelWork& work = inoutState.Work;
    const uint32 worker = inoutState.NextWorker.fetch_add(1, std::memory_order_relaxed);
    while (inoutState.ShouldStop.load(std::memory_order_relaxed) == false)
    {
        if (IsCancellationRequested(work.Cancellation) == true)
        {
            inoutState.IsCancelled.store(true, std::memory_order_relaxed);
            inoutState.ShouldStop.store(true, std::memory_order_relaxed);
            return;
        }
        const uint64 item = inoutState.NextItem.fetch_add(1, std::memory_order_relaxed);
        if (item >= work.ItemCount)
        {
            return;
        }
        const CpuGraphStatus status = work.RunItem(work.ContextOrNull, item, worker);
        inoutState.CompletedItemCount.fetch_add(1, std::memory_order_relaxed);
        if (status != CpuGraphStatus::Success)
        {
            RecordFailure(inoutState, item * 2U + (status == CpuGraphStatus::AccessViolation ? 0U : 1U));
        }
    }
}

[[nodiscard]] JobOutcome RunItemsJob(void* context) noexcept
{
    RunItems(*static_cast<ParallelState*>(context));
    return JobOutcome::Succeeded;
}

[[nodiscard]] CpuGraphStatus
RunJobs(ParallelState& inoutState, JobGraph& inoutJobGraph, JobSystem& inoutJobSystem, uint32 jobCount) noexcept
{
    bool isBuilt = inoutJobGraph.Reset() == JobStatus::Ok;
    for (uint32 index = 0; index < jobCount; ++index)
    {
        JobHandle handle;
        isBuilt = isBuilt == true && inoutJobGraph.Add(RunItemsJob, &inoutState, handle) == JobStatus::Ok;
    }
    if (isBuilt == false || inoutJobGraph.Seal() != JobStatus::Ok ||
        inoutJobSystem.Submit(inoutJobGraph) != JobStatus::Ok)
    {
        return CpuGraphStatus::JobSystemUnavailable;
    }
    JobOutcome outcome = JobOutcome::Pending;
    const JobStatus status = inoutJobSystem.Wait(outcome, true);
    // Returning while a worker can still reach the work would break every storage lease.
    LUDUS_REQUIRE(status == JobStatus::Ok, "Submitted CPU render-graph work could not be joined");
    // Only a concurrent JobSystem::Cancel can stop these callbacks from succeeding.
    return outcome == JobOutcome::Succeeded ? CpuGraphStatus::Success : CpuGraphStatus::Cancelled;
}
} // namespace

uint32 GetParallelJobCount(const JobSystem* jobSystemOrNull, uint64 itemCount) noexcept
{
    if (jobSystemOrNull == nullptr)
    {
        return 1;
    }
    // The calling thread helps while it waits, so it counts as one more worker.
    const uint32 workerCount = jobSystemOrNull->GetWorkerCount();
    const uint32 jobCount = workerCount < MAX_PARALLEL_JOBS ? workerCount + 1U : MAX_PARALLEL_JOBS;
    return itemCount < jobCount ? static_cast<uint32>(itemCount) : jobCount;
}

ParallelResult RunParallel(const ParallelWork& work, JobGraph& inoutJobGraph, JobSystem* jobSystemOrNull) noexcept
{
    LUDUS_ASSERT(work.RunItem != nullptr);
    ParallelState state{ .Work = work };
    ParallelResult result;
    result.JobCount = GetParallelJobCount(jobSystemOrNull, work.ItemCount);
    if (jobSystemOrNull == nullptr)
    {
        RunItems(state);
    }
    else
    {
        result.Status = RunJobs(state, inoutJobGraph, *jobSystemOrNull, result.JobCount);
        result.JobCount = result.Status == CpuGraphStatus::JobSystemUnavailable ? 0 : result.JobCount;
    }
    result.CompletedItemCount = state.CompletedItemCount.load(std::memory_order_relaxed);
    const uint64 failure = state.LowestFailure.load(std::memory_order_relaxed);
    if (failure != NO_FAILURE)
    {
        result.HasFailedItem = true;
        result.FailedItem = failure / 2U;
        result.Status = failure % 2U == 0 ? CpuGraphStatus::AccessViolation : CpuGraphStatus::UnsupportedOperation;
    }
    else if (state.IsCancelled.load(std::memory_order_relaxed) == true)
    {
        result.Status = CpuGraphStatus::Cancelled;
    }
    return result;
}
} // namespace ludus::graphics::render_graph_cpu::internal
