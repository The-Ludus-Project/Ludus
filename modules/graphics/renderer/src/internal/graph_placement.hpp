#pragma once

#include <ludus/graphics/renderer/graph_placement.hpp>

namespace ludus::graphics::renderer::internal
{
/// Shared bounded search for synthetic inventories and the live owner-thread entry point.
[[nodiscard]] bool SelectGraphPlacement(const GraphTopology& topology,
                                        const GraphEligibility& inventory,
                                        GraphScheduleRequest request,
                                        const GraphPlacementCosts& costs,
                                        GraphSchedule& inoutSchedule,
                                        GraphPlacementReport& outReport) noexcept;
} // namespace ludus::graphics::renderer::internal
