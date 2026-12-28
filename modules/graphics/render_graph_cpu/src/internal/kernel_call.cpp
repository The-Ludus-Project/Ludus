#include "kernel_call.hpp"

#include <ludus/foundation/base/core.h>

#include "texture_view.hpp"

namespace ludus::graphics::render_graph_cpu::internal
{
using content::render_graph_format::CpuGroupRange;
using foundation::uint32;

CpuGraphStatus CallKernel(const CpuKernelEntryPoints& entryPoints,
                          CpuGroupRange groups,
                          void* globals,
                          KernelCounters& inoutCounters) noexcept
{
    // Drop records that an unrelated use of the same kernel left on this thread.
    static_cast<void>(entryPoints.TakeAccessFailuresOrNull());
    static_cast<void>(TakeTextureEvents());
    entryPoints.MainOrNull(&groups, nullptr, globals);
    const uint32 accessFailureCount = entryPoints.TakeAccessFailuresOrNull();
    const TextureEvents events = TakeTextureEvents();
    if (events.OutsideTexelCount != 0)
    {
        inoutCounters.OutsideTexelCount.fetch_add(events.OutsideTexelCount, std::memory_order_relaxed);
    }
    if (accessFailureCount == 0 && events.UnsupportedOperationCount == 0)
    {
        return CpuGraphStatus::Success;
    }
    inoutCounters.AccessFailureCount.fetch_add(accessFailureCount, std::memory_order_relaxed);
    inoutCounters.UnsupportedOperationCount.fetch_add(events.UnsupportedOperationCount, std::memory_order_relaxed);
    return accessFailureCount != 0 ? CpuGraphStatus::AccessViolation : CpuGraphStatus::UnsupportedOperation;
}

void ReportKernelCounters(const KernelCounters& counters, CpuExecutionReport& inoutReport) noexcept
{
    inoutReport.AccessFailureCount += counters.AccessFailureCount.load(std::memory_order_relaxed);
    inoutReport.UnsupportedOperationCount += counters.UnsupportedOperationCount.load(std::memory_order_relaxed);
    inoutReport.OutsideTexelCount += counters.OutsideTexelCount.load(std::memory_order_relaxed);
}
} // namespace ludus::graphics::render_graph_cpu::internal
