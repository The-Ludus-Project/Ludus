#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/threading/jobs.hpp>

#include <ludus/graphics/render_graph_cpu/executor.hpp>

namespace ludus::graphics::render_graph_cpu::internal
{
/// Most jobs that one dispatch submits.
inline constexpr foundation::uint32 MAX_DISPATCH_JOBS = 256;

/// One bound dispatch. Workers only read it.
struct DispatchDescription final
{
    CpuKernelEntryPoints EntryPoints;
    content::render_graph_format::CpuGroupRange Groups;
    void* GlobalsOrNull = nullptr;
    foundation::uint32 GroupsPerRange = 1;
    CpuCancellation Cancellation;
};

/// Run every group range of a dispatch and return after all of them have finished.
/// @param description Validated dispatch; its bindings must stay leased until the call returns.
/// @param inoutJobGraph Idle graph with room for MAX_DISPATCH_JOBS.
/// @param jobSystemOrNull Workers, or null for the calling thread in ascending range order.
/// @param inoutReport Counters and failed range to update.
[[nodiscard]] CpuGraphStatus RunDispatch(const DispatchDescription& description,
                                         foundation::threading::JobGraph& inoutJobGraph,
                                         foundation::threading::JobSystem* jobSystemOrNull,
                                         CpuExecutionReport& inoutReport) noexcept;
} // namespace ludus::graphics::render_graph_cpu::internal
