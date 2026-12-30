#pragma once

#include <ludus/graphics/renderer/graph_schedule.hpp>

namespace ludus::graphics::renderer::internal
{
/// Resolve hard pins and co-location constraints before enumerating automatic layouts.
using GraphAssignments = foundation::StaticArray<foundation::uint32, MAX_GRAPH_OPERATIONS>;
struct GraphPlacementDomain final
{
    GraphAssignments Leaders{};
    GraphAssignments Allowed{};
};

[[nodiscard]] bool ResolveGraphPlacement(const GraphTopology& topology,
                                         const GraphEligibility& inventory,
                                         const GraphScheduleRequest& request,
                                         GraphPlacementDomain& outDomain,
                                         GraphPlanFailure& outFailure) noexcept;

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
