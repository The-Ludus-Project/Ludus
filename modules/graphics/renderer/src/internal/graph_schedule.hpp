#pragma once

#include <ludus/graphics/renderer/graph_schedule.hpp>

namespace ludus::graphics::renderer::internal
{
/// Synthetic profiles and the live RHI entry point share this exact preflight.
[[nodiscard]] bool BuildGraphSchedule(const GraphTopology& topology,
                                      const GraphEligibility& inventory,
                                      const GraphScheduleRequest& request,
                                      GraphSchedule& inoutSchedule,
                                      GraphPlanFailure& outFailure) noexcept;

/// Validate copy lifetimes, aliasing, scratch, pitches and heap reservations.
[[nodiscard]] bool ReserveGraphStorage(const GraphTopology& topology,
                                       const GraphScheduleRequest& request,
                                       GraphSchedule& inoutSchedule,
                                       GraphPlanFailure& outFailure) noexcept;
} // namespace ludus::graphics::renderer::internal
