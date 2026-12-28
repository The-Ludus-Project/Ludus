#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/threading/jobs.hpp>

#include <ludus/graphics/render_graph_cpu/executor.hpp>
#include <ludus/graphics/render_graph_cpu/raster.hpp>

namespace ludus::graphics::render_graph_cpu::internal
{
/// Check a raster pass and lease every version that it uses.
/// @param maximumPrimitiveCount Triangles that all draws of the pass may contain together.
/// @param inoutReport Receives the rejected draw and binding.
[[nodiscard]] CpuGraphStatus PlanRasterPass(CpuResourceStore& inoutStore,
                                            const CpuRasterPass& pass,
                                            foundation::uint64 maximumPrimitiveCount,
                                            CpuExecutionReport& inoutReport) noexcept;

/// Run a planned raster pass and end its uses on success. A failure leaves them for the plan's rollback.
/// @param inoutJobGraph Idle graph with room for MAX_PARALLEL_JOBS.
/// @param jobSystemOrNull Workers, or null for the calling thread.
[[nodiscard]] CpuGraphStatus RunRasterPass(CpuResourceStore& inoutStore,
                                           const CpuRasterPass& pass,
                                           const CpuCancellation& cancellation,
                                           foundation::threading::JobGraph& inoutJobGraph,
                                           foundation::threading::JobSystem* jobSystemOrNull,
                                           CpuExecutionReport& inoutReport) noexcept;
} // namespace ludus::graphics::render_graph_cpu::internal
