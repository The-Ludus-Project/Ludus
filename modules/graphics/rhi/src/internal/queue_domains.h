#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/raster.h>

// R15b backend contract for an asynchronous ordered-graph schedule
// (docs/architecture/rhi-gdi.md#schedule-comparison-for-r15). The ordered encoder drives one queue
// program per graph execution, between passes and with no open encoder:
//
//   QueuePrepareGraph (preflight, no side effects)
//   QueueBeginGraph   the direct queue signals its earlier work; the asynchronous queue waits on it
//   { QueueSignal | QueueSelect | QueueWait }*  one per planned signal, queue change and wait
//   QueueEndGraph     the asynchronous queue signals its last work and is submitted; the direct
//                     queue waits on that signal (the completion join), so the frame's token
//                     completes only after both queues
//
// QueueEndGraph also closes a program that a failure interrupted. Backends without an asynchronous
// compute queue implement every call as Unsupported; the planner never reaches them, because an
// asynchronous schedule compiles only with DeviceFeatures::HasAsyncComputeQueue.
namespace ludus::graphics::rhi::backend
{
/// Check, without side effects, that the open or next frame can hold another queue program.
/// @return Ready, or CapacityExceeded when the frame already holds its bounded program count.
[[nodiscard]] RasterStatus QueuePrepareGraph() noexcept;
/// Start a program in the acquired frame; the direct queue stays selected.
/// @return Ready; OutOfMemory when a native command buffer or event cannot be created.
[[nodiscard]] RasterStatus QueueBeginGraph() noexcept;
/// Route the following pass commands to queue.
[[nodiscard]] RasterStatus QueueSelect(GraphQueue queue) noexcept;
/// Signal, on the selected queue, the completion of every command it has so far.
/// @param afterPass Authored pass the signal follows, for the backend trace.
/// @param outValue Receives the value a QueueWait on this queue must name.
/// @return Ready; IdentityExhausted when the queue's signal values are exhausted.
[[nodiscard]] RasterStatus QueueSignal(foundation::uint32 afterPass, foundation::uint64& outValue) noexcept;
/// Make the selected queue wait, before its following commands, for a signal of the other queue.
/// @param signalQueue Queue that issued value; never the selected queue.
/// @param value Value a QueueSignal on signalQueue returned in this program.
/// @param beforePass Authored pass the wait precedes, for the backend trace.
[[nodiscard]] RasterStatus
QueueWait(GraphQueue signalQueue, foundation::uint64 value, foundation::uint32 beforePass) noexcept;
/// Finish the program and select the direct queue again; idempotent and safe after a failure.
/// @return Ready. A backend that cannot split the direct queue's submission at the join still
/// makes the direct queue wait for the asynchronous queue before the frame completes.
[[nodiscard]] RasterStatus QueueEndGraph() noexcept;
} // namespace ludus::graphics::rhi::backend
