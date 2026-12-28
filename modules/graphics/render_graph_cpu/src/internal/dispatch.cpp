#include "dispatch.hpp"

#include <ludus/foundation/base/core.h>

#include "kernel_call.hpp"
#include "parallel.hpp"

#include <atomic>

namespace ludus::graphics::render_graph_cpu::internal
{
using content::render_graph_format::CpuGroupRange;
using foundation::uint32;
using foundation::uint64;
using foundation::threading::JobGraph;
using foundation::threading::JobSystem;

namespace
{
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
    std::atomic<uint64> CompletedGroupCount{0};
    KernelCounters Counters{};
};

[[nodiscard]] CpuGraphStatus RunRange(void* context, uint64 item, uint32 /*worker*/) noexcept
{
    DispatchState& state = *static_cast<DispatchState*>(context);
    const DispatchDescription& description = state.Description;
    const CpuGroupRange range = state.Partition.GetRange(item);
    const CpuGraphStatus status = CallKernel(description.EntryPoints, range, description.GlobalsOrNull, state.Counters);
    state.CompletedGroupCount.fetch_add(range.End[0] - range.Start[0], std::memory_order_relaxed);
    return status;
}
} // namespace

CpuGraphStatus RunDispatch(const DispatchDescription& description,
                           JobGraph& inoutJobGraph,
                           JobSystem* jobSystemOrNull,
                           CpuExecutionReport& inoutReport) noexcept
{
    const RangePartition partition(description.Groups, description.GroupsPerRange);
    DispatchState state{ .Description = description, .Partition = partition };
    const ParallelWork work
    {
        .RunItem = RunRange,
        .ContextOrNull = &state,
        .ItemCount = partition.GetRangeCount(),
        .Cancellation = description.Cancellation,
    };
    const ParallelResult result = RunParallel(work, inoutJobGraph, jobSystemOrNull);
    inoutReport.CompletedGroupCount += state.CompletedGroupCount.load(std::memory_order_relaxed);
    inoutReport.RangeCount += result.CompletedItemCount;
    ReportKernelCounters(state.Counters, inoutReport);
    if (result.JobCount > inoutReport.MaxJobCount)
    {
        inoutReport.MaxJobCount = result.JobCount;
    }
    if (result.HasFailedItem == true)
    {
        inoutReport.FailedGroups = partition.GetRange(result.FailedItem);
    }
    return result.Status;
}
} // namespace ludus::graphics::render_graph_cpu::internal
