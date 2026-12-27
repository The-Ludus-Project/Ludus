#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/threading/jobs.hpp>

#include <ludus/graphics/render_graph_cpu/binding.hpp>
#include <ludus/graphics/render_graph_cpu/status.hpp>

namespace ludus::graphics::render_graph_cpu::internal
{
/// Most jobs that one parallel run submits.
inline constexpr foundation::uint32 MAX_PARALLEL_JOBS = 256;

/// Independent items that any worker may run. Workers only read this description.
struct ParallelWork final
{
    /// Run one item and return Success, AccessViolation or UnsupportedOperation. Two concurrent calls never share a
    /// worker index, which is below GetParallelJobCount.
    CpuGraphStatus (*RunItem)(void* context, foundation::uint64 item, foundation::uint32 worker) noexcept = nullptr;
    void* ContextOrNull = nullptr;
    foundation::uint64 ItemCount = 0;
    CpuCancellation Cancellation;
};

/// Outcome of one parallel run.
struct ParallelResult final
{
    /// The status of the lowest failed item, else Cancelled, JobSystemUnavailable or Success.
    CpuGraphStatus Status = CpuGraphStatus::Success;
    foundation::uint64 FailedItem = 0;         ///< Lowest failed item, when an item failed.
    foundation::uint64 CompletedItemCount = 0; ///< Items that returned, including failed ones.
    foundation::uint32 JobCount = 0;           ///< Submitted jobs; zero when the job system refused them.
    bool HasFailedItem = false;                ///< Whether FailedItem is set.
};

/// Return the jobs, and so the distinct worker indices, that a run over itemCount items uses.
[[nodiscard]] foundation::uint32 GetParallelJobCount(const foundation::threading::JobSystem* jobSystemOrNull,
                                                     foundation::uint64 itemCount) noexcept;

/// Run every item and return after all started items have finished.
/// @param work Items and their context, which must stay valid until the call returns.
/// @param inoutJobGraph Idle graph with room for MAX_PARALLEL_JOBS.
/// @param jobSystemOrNull Workers, or null for the calling thread in ascending item order.
[[nodiscard]] ParallelResult RunParallel(const ParallelWork& work,
                                         foundation::threading::JobGraph& inoutJobGraph,
                                         foundation::threading::JobSystem* jobSystemOrNull) noexcept;
} // namespace ludus::graphics::render_graph_cpu::internal
