#pragma once

#include <ludus/graphics/renderer/graph_placement.hpp>

namespace ludus::graphics::renderer
{
/// Placement is independent of whether unrelated owners may overlap.
enum class GraphPlacement : foundation::uint8
{
    Single,    ///< Exactly one owner, with no placement search or transfers.
    Explicit,  ///< Apply hard pins and the requested default.
    Automatic, ///< Search eligible assignments while preserving every hard pin.
};

/// External controls for one selected configuration. All borrowed inputs need only survive planning.
struct GraphExecutionRequest final
{
    GraphPlacement Placement = GraphPlacement::Single; ///< No implicit search or fallback.
    GraphExecutorRequest Allowed{};                    ///< Live sessions, with the optional CPU first.
    GraphScheduleRequest Schedule{};                   ///< Pins, overlap, frame inputs and storage limits.
    GraphPlacementCosts Costs{};                       ///< Optional observations for automatic placement.
    foundation::Sha256Digest Expected{};               ///< Nonzero for a frozen replay with explicit assignments.
};

/// Validate without submitting. On success pass the returned schedule to GraphFrameRunner.
/// Failure preserves the previous schedule and reports a repair through GetGraphPlanRepair.
[[nodiscard]] bool PlanGraphExecution(const GraphExecutorPlan& plan,
                                      const GraphTopology& topology,
                                      const GraphExecutionRequest& request,
                                      GraphSchedule& inoutSchedule,
                                      GraphPlacementReport& outReport) noexcept;

/// Export an accepted schedule for inspection and replay. Use the pass owners as hard pins
/// in original pass order and the digest as Expected. No handles or native pointers are persisted.
/// The caller supplies bounded UTF-8 storage. Failure leaves outSize unchanged.
[[nodiscard]] bool WriteGraphExecution(const GraphTopology& topology,
                                       const GraphExecutionRequest& request,
                                       const GraphSchedule& schedule,
                                       const GraphPlacementReport& report,
                                       foundation::BorrowedView<foundation::uint8> outBytes,
                                       foundation::usize& outSize) noexcept;
} // namespace ludus::graphics::renderer
