#pragma once

#include <ludus/graphics/renderer/graph_schedule.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>

namespace ludus::graphics::renderer
{
/// Upper bound on complete placement trials, including single-owner controls.
inline constexpr foundation::usize MAX_GRAPH_PLACEMENTS = 64;

/// Evidence for one duration or route. Missing inputs are counted separately from known zero costs.
enum class GraphCostSource : foundation::uint8
{
    Missing,   ///< No observation for this assignment.
    Estimated, ///< Approximation, for example a host-observed queue envelope.
    Measured,  ///< Matched observation for this plan, device and workload.
};

/// Time for one pass on one allowed owner.
struct GraphPassCost final
{
    foundation::uint64 Nanoseconds = 0;                ///< Excludes independent queue and transfer charges.
    GraphCostSource Source = GraphCostSource::Missing; ///< Reliability of this duration.
};

/// Reuse a resolved RHI sample for a single physical operation belonging to one logical pass.
/// The caller matches the recorded graph, session, frame and qualified scope and verifies it
/// contains one operation. Unavailable, merged, mismatched or invalid durations return Missing.
/// Positive fractional nanoseconds round up.
[[nodiscard]] GraphPassCost GetGraphPassCost(const rhi::GpuPassTiming& sample,
                                             foundation::uint64 scopeIdentity) noexcept;

/// Cost per transferred replica for a directed pair of owners, including both legs of a staged route.
struct GraphLinkCost final
{
    foundation::uint64 LatencyNanoseconds = 0; ///< Fixed transfer setup.
    foundation::uint64 SampleBytes = 0;        ///< Padded payload used to measure bandwidth. Zero means unknown.
    foundation::uint64 SampleNanoseconds = 0;  ///< Time for SampleBytes, excluding fixed charges.
    foundation::uint64 SynchronizationNanoseconds = 0; ///< Completion and hand-off before consumption.
    GraphCostSource Source = GraphCostSource::Missing; ///< Confidence in the complete route.
};

/// Execution observations indexed by the allowed executor ordinal.
using GraphPassCosts = foundation::StaticArray<GraphPassCost, MAX_GRAPH_EXECUTORS>;
/// Outgoing links indexed by destination executor ordinal.
using GraphLinkCosts = foundation::StaticArray<GraphLinkCost, MAX_GRAPH_EXECUTORS>;

/// Optional observations for the supplied inventory, in its exact order. Borrowed only during selection.
struct GraphPlacementCosts final
{
    foundation::Sha256Digest Identity{}; ///< Must match the inventory for supplied observations. Zero for no data.
    foundation::BorrowedView<const GraphPassCosts> Passes{nullptr, 0};    ///< Empty or one row per original pass.
    foundation::StaticArray<GraphLinkCosts, MAX_GRAPH_EXECUTORS> Links{}; ///< Source then destination.
    foundation::StaticArray<foundation::uint64, MAX_GRAPH_EXECUTORS> QueueDelays{}; ///< Initial backlog in ns.
};

/// Inspection record for one distinct assignment in stable trial order. Times are modeled nanoseconds.
/// Unknown terms are omitted from durations. Totals across parallel work may exceed the critical path.
struct GraphPlacementTrial final
{
    foundation::StaticArray<foundation::uint32, MAX_GRAPH_OPERATIONS> Owners{}; ///< Original pass order.
    GraphPlanFailure Failure{};                    ///< Rejected trials carry the explicit planner's repair context.
    foundation::uint32 SingleOwner = GRAPH_ABSENT; ///< Control owner when all passes share it.
    foundation::uint32 Missing = 0;                ///< Unobserved pass and transfer costs.
    foundation::uint32 Estimated = 0;              ///< Terms based on approximations.
    foundation::uint64 CriticalPath = 0;           ///< Modeled completion of the last retiring task.
    foundation::uint64 QueueWait = 0;              ///< Sum of waits after inputs are ready.
    foundation::uint64 Transfer = 0;               ///< Setup and payload duration, counting each incoming replica once.
    foundation::uint64 Synchronization = 0;        ///< Total hand-off time.
    foundation::uint64 TransferBytes = 0;          ///< Padded traffic including both legs between GPUs.
    foundation::uint64 PeakBytes = 0; ///< Sum of owner peaks and host staging, excluding duplicate heap charges.
};

/// Owned diagnostics for the most recent attempt. No borrowed request storage is retained.
struct GraphPlacementReport final
{
    foundation::Array<GraphPlacementTrial> Trials; ///< Admitted and rejected layouts.
    foundation::uint32 Selected = GRAPH_ABSENT;    ///< Winning trial, absent on failure.
    bool IsTruncated = false;                      ///< Further permutations exist beyond the search budget.
    GraphPlanFailure Failure{};                    ///< Input error or a representative rejection when none succeeded.
};

/// Opt in to bounded placement on the owner thread between frames. Pins are hard constraints.
/// DefaultOwner is ignored. The caller supplies the current allowed inventory and matching costs.
/// Prefer fewer missing terms, then shorter critical path, smaller peak, fewer transferred bytes
/// and stable generation order. A failed search preserves inoutSchedule and replaces outReport.
/// The winning schedule has the same lifetime and execution contract as PlanGraphSchedule.
[[nodiscard]] bool PlanAutomaticGraphSchedule(const GraphTopology& topology,
                                              const GraphEligibility& inventory,
                                              const GraphScheduleRequest& request,
                                              const GraphPlacementCosts& costs,
                                              GraphSchedule& inoutSchedule,
                                              GraphPlacementReport& outReport) noexcept;

/// At a frame boundary, revalidate a previously admitted schedule with current inputs and budgets.
/// Keep exact owners, generations, policy and order. Pins must still agree. DefaultOwner is ignored.
/// Changes to the graph identity or inventory require explicit replanning. Failure leaves the
/// schedule intact. Call on the owner thread after all users of the old schedule have retired.
[[nodiscard]] bool ReplayGraphSchedule(const GraphTopology& topology,
                                       const GraphEligibility& inventory,
                                       const GraphScheduleRequest& request,
                                       GraphSchedule& inoutSchedule,
                                       GraphPlanFailure& outFailure) noexcept;
} // namespace ludus::graphics::renderer
