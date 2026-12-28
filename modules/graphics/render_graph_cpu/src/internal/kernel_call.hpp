#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/render_graph_cpu/executor.hpp>

#include <atomic>

namespace ludus::graphics::render_graph_cpu::internal
{
/// Failure and texture records of every kernel call of one pass. Workers add to it concurrently.
struct KernelCounters final
{
    std::atomic<foundation::uint64> AccessFailureCount{0};
    std::atomic<foundation::uint64> UnsupportedOperationCount{0};
    std::atomic<foundation::uint64> OutsideTexelCount{0};
};

/// Run one group range on the calling thread and count what its checked accesses recorded.
/// @param groups Groups to run. The kernel receives a copy.
/// @param globals Complete globals block, aligned to CPU_BINDING_ALIGNMENT.
/// @return Success, AccessViolation or UnsupportedOperation.
[[nodiscard]] CpuGraphStatus CallKernel(const CpuKernelEntryPoints& entryPoints,
                                        content::render_graph_format::CpuGroupRange groups,
                                        void* globals,
                                        KernelCounters& inoutCounters) noexcept;

/// Add the counters of a joined pass to its report.
void ReportKernelCounters(const KernelCounters& counters, CpuExecutionReport& inoutReport) noexcept;
} // namespace ludus::graphics::render_graph_cpu::internal
