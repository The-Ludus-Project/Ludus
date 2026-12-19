#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/graph.h>

// R15b queue planning for an asynchronous ordered-graph schedule
// (docs/architecture/rhi-gdi.md#schedule-comparison-for-r15). The planner turns the compiled
// semantic dependencies into native cross-queue waits. A queue executes its passes in authored
// order, and a wait on another queue's signal after pass S orders every earlier pass of that queue,
// so each pass needs at most one wait: on the latest pass of the other queue that must precede it,
// through any chain of dependencies, including chains through culled passes that never execute.
//
// Neil Henning, "OpenCL to Vulkan: A Porting Guide", slides 13-18
// (https://www.neilhenning.dev/wp-content/uploads/2015/03/OpenCL-to-Vulkan-A-Porting-Guide.pdf#page=13),
// separates recording, queue execution and completion; the plan keeps the three apart: it decides
// only where each queue signals and waits, while completion stays the direct queue's frame token.
namespace ludus::graphics::rhi::internal
{
/// Queue domains of an asynchronous schedule: GraphQueue::Direct and GraphQueue::AsyncCompute.
inline constexpr foundation::usize GRAPH_QUEUE_COUNT = 2;
/// Planner input for one authored pass.
struct GraphQueuePass final
{
    /// Root analysis kept the pass; culled passes never execute.
    bool IsLive = false;
    /// Queue the compiled schedule runs the pass on.
    GraphQueue Queue = GraphQueue::Direct;
};
/// Planner output for one authored pass.
struct GraphQueuePassPlan final
{
    /// The pass's queue signals right after it (after its raster group) for a later wait.
    bool ShouldSignalAfter = false;
    /// Live pass of the other queue whose signal this pass's queue waits for before the pass
    /// starts; GRAPH_EXTERNAL_INDEX when no wait is encoded before it.
    foundation::uint32 WaitSignal = GRAPH_EXTERNAL_INDEX;
    /// A wait entry already reports this pass's encoded wait as its own.
    bool IsWaitClaimed = false;
    /// Encode-time native signal value after this pass; zero until the encoder signals it.
    foundation::uint64 SignalValue = 0;
    /// Latest live pass of each queue that must complete before this pass starts, including the
    /// pass itself on its own queue; GRAPH_EXTERNAL_INDEX for none. Indexed by GraphQueue.
    foundation::StaticArray<foundation::uint32, GRAPH_QUEUE_COUNT> Latest{GRAPH_EXTERNAL_INDEX, GRAPH_EXTERNAL_INDEX};
};
/// Totals of one plan.
struct GraphQueuePlanSummary final
{
    /// Cross-queue dependency entries written to the wait output.
    foundation::uint32 QueueWaitCount = 0;
    /// Native waits per execution: per-pass waits, plus the asynchronous queue's wait for the
    /// direct queue's earlier work and the completion join when asynchronous passes exist.
    foundation::uint32 EncodedQueueWaits = 0;
    /// Live passes on the asynchronous compute queue.
    foundation::uint32 AsyncComputePasses = 0;
    /// Last live asynchronous pass, whose queue signals the completion join; GRAPH_EXTERNAL_INDEX
    /// when the plan has no asynchronous pass.
    foundation::uint32 JoinSignal = GRAPH_EXTERNAL_INDEX;
};
/// Index of a queue in plan arrays.
[[nodiscard]] constexpr foundation::usize GetGraphQueueIndex(GraphQueue queue) noexcept
{
    return static_cast<foundation::usize>(queue);
}
/// The later of two pass indices, where GRAPH_EXTERNAL_INDEX means none.
[[nodiscard]] constexpr foundation::uint32 GetLaterPass(foundation::uint32 a, foundation::uint32 b) noexcept
{
    if (a == GRAPH_EXTERNAL_INDEX)
    {
        return b;
    }
    if (b == GRAPH_EXTERNAL_INDEX)
    {
        return a;
    }
    return a > b ? a : b;
}
/// @brief Plan the native cross-queue waits of an asynchronous schedule.
///
/// Dependencies must name passes below passes.GetSize() or GRAPH_EXTERNAL_INDEX, with Before
/// earlier than After for two authored passes, as CompileOrderedGraph reports them. A dependency
/// touching a culled pass gets no wait entry, but its ordering still reaches live passes through
/// GraphQueuePassPlan::Latest. Imports are treated as direct-queue work before the graph and
/// final external uses as direct-queue work after the completion join.
/// @param passes One entry per authored pass.
/// @param dependencies The compiled dependencies in report order.
/// @param outPasses Same size as passes; overwritten.
/// @param outWaits Capacity of at least dependencies.GetSize(); receives QueueWaitCount entries.
/// @param outSummary Overwritten.
/// @return False, with outputs unspecified, for mismatched sizes or a malformed dependency.
[[nodiscard]] inline bool PlanGraphQueues(foundation::BorrowedView<const GraphQueuePass> passes,
                                          foundation::BorrowedView<const GraphDependency> dependencies,
                                          foundation::BorrowedView<GraphQueuePassPlan> outPasses,
                                          foundation::BorrowedView<GraphQueueWait> outWaits,
                                          GraphQueuePlanSummary& outSummary) noexcept
{
    using foundation::uint32;
    using foundation::usize;
    outSummary = {};
    if (outPasses.GetSize() != passes.GetSize() || outWaits.GetSize() < dependencies.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < dependencies.GetSize(); ++i)
    {
        const GraphDependency& edge = dependencies[i];
        const bool isBeforeValid = edge.Before == GRAPH_EXTERNAL_INDEX || edge.Before < passes.GetSize();
        const bool isAfterValid = edge.After == GRAPH_EXTERNAL_INDEX || edge.After < passes.GetSize();
        const bool isOrdered =
            edge.Before == GRAPH_EXTERNAL_INDEX || edge.After == GRAPH_EXTERNAL_INDEX || edge.Before < edge.After;
        if (isBeforeValid == false || isAfterValid == false || isOrdered == false)
        {
            return false;
        }
    }
    foundation::StaticArray<uint32, GRAPH_QUEUE_COUNT> waited{GRAPH_EXTERNAL_INDEX, GRAPH_EXTERNAL_INDEX};
    for (usize p = 0; p < passes.GetSize(); ++p)
    {
        GraphQueuePassPlan& plan = outPasses[p];
        plan = {};
        const bool isLive = passes[p].IsLive;
        const usize own = GetGraphQueueIndex(passes[p].Queue);
        const usize other = GRAPH_QUEUE_COUNT - 1 - own;
        uint32 required = GRAPH_EXTERNAL_INDEX;
        for (usize i = 0; i < dependencies.GetSize(); ++i)
        {
            const GraphDependency& edge = dependencies[i];
            if (edge.After != p || edge.Before == GRAPH_EXTERNAL_INDEX)
            {
                continue;
            }
            const GraphQueuePassPlan& before = outPasses[edge.Before];
            for (usize queue = 0; queue < GRAPH_QUEUE_COUNT; ++queue)
            {
                plan.Latest[queue] = GetLaterPass(plan.Latest[queue], before.Latest[queue]);
            }
            required = GetLaterPass(required, before.Latest[other]);
        }
        if (isLive == false)
        {
            continue;
        }
        plan.Latest[own] = static_cast<uint32>(p);
        if (passes[p].Queue == GraphQueue::AsyncCompute)
        {
            ++outSummary.AsyncComputePasses;
            outSummary.JoinSignal = static_cast<uint32>(p);
        }
        if (required != GRAPH_EXTERNAL_INDEX && (waited[own] == GRAPH_EXTERNAL_INDEX || required > waited[own]))
        {
            plan.WaitSignal = required;
            outPasses[required].ShouldSignalAfter = true;
            waited[own] = required;
            ++outSummary.EncodedQueueWaits;
        }
    }
    if (outSummary.AsyncComputePasses != 0)
    {
        constexpr uint32 BOUNDARY_WAITS = 2; // The wait for earlier direct work and the completion join.
        outSummary.EncodedQueueWaits += BOUNDARY_WAITS;
    }
    bool isStartClaimed = false;
    bool isJoinClaimed = false;
    for (usize i = 0; i < dependencies.GetSize(); ++i)
    {
        const GraphDependency& edge = dependencies[i];
        const bool isBeforeExternal = edge.Before == GRAPH_EXTERNAL_INDEX;
        const bool isAfterExternal = edge.After == GRAPH_EXTERNAL_INDEX;
        if ((isBeforeExternal == false && passes[edge.Before].IsLive == false) ||
            (isAfterExternal == false && passes[edge.After].IsLive == false))
        {
            continue;
        }
        const GraphQueue signalQueue = isBeforeExternal == true ? GraphQueue::Direct : passes[edge.Before].Queue;
        const GraphQueue waitQueue = isAfterExternal == true ? GraphQueue::Direct : passes[edge.After].Queue;
        if (signalQueue == waitQueue)
        {
            continue;
        }
        GraphQueueWait& wait = outWaits[outSummary.QueueWaitCount++];
        wait =
        {
            .Dependency = static_cast<uint32>(i),
            .Signal = edge.Before,
            .Wait = edge.After,
            .SignalQueue = signalQueue,
            .WaitQueue = waitQueue,
            .IsEncoded = false,
        };
        if (isBeforeExternal == true)
        {
            wait.IsEncoded = isStartClaimed == false;
            isStartClaimed = true;
        }
        else if (isAfterExternal == true)
        {
            wait.IsEncoded = isJoinClaimed == false;
            isJoinClaimed = true;
        }
        else
        {
            // The first entry naming the awaited signal claims the encoded wait; every other entry is
            // satisfied by it or by an earlier wait or by queue order.
            GraphQueuePassPlan& after = outPasses[edge.After];
            wait.IsEncoded = after.WaitSignal == edge.Before && after.IsWaitClaimed == false;
            after.IsWaitClaimed = after.IsWaitClaimed == true || wait.IsEncoded == true;
        }
    }
    return true;
}
} // namespace ludus::graphics::rhi::internal
