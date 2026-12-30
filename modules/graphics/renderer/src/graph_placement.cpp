#include "internal/graph_placement.hpp"
#include "internal/graph_schedule.hpp"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/graphics/renderer/graph_placement.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using internal::GraphAssignments;
using internal::GraphPlacementDomain;
using QueueTimes = StaticArray<uint64, MAX_GRAPH_EXECUTORS>;

uint64 GetLaterTime(uint64 first, uint64 second) noexcept
{
    return first > second ? first : second;
}

GraphPassCost GetCost(const GraphPlacementCosts& costs, uint32 pass, uint32 owner) noexcept
{
    return costs.Passes.IsEmpty() == true ? GraphPassCost{} : costs.Passes[pass][owner];
}

bool AccountTransfer(const GraphLinkCost& link,
                     uint64 bytes,
                     uint64& inoutReady,
                     GraphPlacementTrial& inoutTrial) noexcept
{
    if (TryAdd(inoutTrial.TransferBytes, bytes, inoutTrial.TransferBytes) == false)
    {
        return false;
    }
    if (link.Source == GraphCostSource::Missing || link.SampleBytes == 0)
    {
        ++inoutTrial.Missing;
        return true;
    }
    if (link.Source == GraphCostSource::Estimated)
    {
        ++inoutTrial.Estimated;
    }
    uint64 scaled = 0;
    if (TryMultiply(bytes, link.SampleNanoseconds, scaled) == false)
    {
        return false;
    }
    const uint64 payload = scaled / link.SampleBytes + (scaled % link.SampleBytes == 0 ? 0U : 1U);
    uint64 duration = 0;
    return TryAdd(payload, link.LatencyNanoseconds, duration) == true &&
           TryAdd(inoutTrial.Transfer, duration, inoutTrial.Transfer) == true &&
           TryAdd(inoutTrial.Synchronization, link.SynchronizationNanoseconds, inoutTrial.Synchronization) == true &&
           TryAdd(inoutReady, duration, inoutReady) == true &&
           TryAdd(inoutReady, link.SynchronizationNanoseconds, inoutReady) == true;
}

bool Score(const GraphSchedule& plan, const GraphPlacementCosts& costs, GraphPlacementTrial& inoutTrial) noexcept
{
    inoutTrial.PeakBytes = plan.Peak.Staging;
    for (uint64 bytes : plan.Peak.Owners)
    {
        if (TryAdd(inoutTrial.PeakBytes, bytes, inoutTrial.PeakBytes) == false)
        {
            return false;
        }
    }
    StaticArray<uint64, MAX_GRAPH_OPERATIONS> ends{};
    QueueTimes queues = costs.QueueDelays;
    for (usize slot = 0; slot < plan.Order.GetSize(); ++slot)
    {
        const uint32 index = plan.Order[slot];
        const GraphScheduledPass& pass = plan.Passes[index];
        uint64 ready = plan.CanOverlap == true ? 0 : inoutTrial.CriticalPath;
        for (usize prior = 0; prior < slot; ++prior)
        {
            const uint32 producer = plan.Order[prior];
            if (pass.Waits.IsSet(producer) == true)
            {
                ready = GetLaterTime(ready, ends[producer]);
            }
        }
        // First is the earliest reader in topological order. The destination queue carries
        // the completion forward to every later reader of this same version.
        for (const GraphResidentCopy& copy : plan.Copies)
        {
            if (copy.Source == GRAPH_ABSENT || copy.First != slot)
            {
                continue;
            }
            const uint32 source = plan.Copies[copy.Source].Owner;
            uint64 start = copy.Producer == GRAPH_ABSENT ? 0 : ends[copy.Producer];
            if (plan.CanOverlap == false)
            {
                start = GetLaterTime(start, inoutTrial.CriticalPath);
            }
            uint64 end = GetLaterTime(start, GetLaterTime(queues[source], queues[copy.Owner]));
            if (TryAdd(inoutTrial.QueueWait, end - start, inoutTrial.QueueWait) == false ||
                AccountTransfer(costs.Links[source][copy.Owner], copy.StagingBytes, end, inoutTrial) == false)
            {
                return false;
            }
            queues[source] = end;
            queues[copy.Owner] = end;
            ready = GetLaterTime(ready, end);
        }
        const GraphPassCost cost = GetCost(costs, index, pass.Owner);
        if (cost.Source == GraphCostSource::Missing)
        {
            ++inoutTrial.Missing;
        }
        if (cost.Source == GraphCostSource::Estimated)
        {
            ++inoutTrial.Estimated;
        }
        const uint64 start = GetLaterTime(ready, queues[pass.Owner]);
        const uint64 duration = cost.Source == GraphCostSource::Missing ? 0 : cost.Nanoseconds;
        if (TryAdd(inoutTrial.QueueWait, start - ready, inoutTrial.QueueWait) == false ||
            TryAdd(start, duration, ends[index]) == false)
        {
            return false;
        }
        queues[pass.Owner] = ends[index];
        inoutTrial.CriticalPath = GetLaterTime(inoutTrial.CriticalPath, ends[index]);
    }
    return true;
}

bool IsBetter(const GraphPlacementTrial& trial, const GraphPlacementTrial& best) noexcept
{
    if (trial.Missing != best.Missing)
    {
        return trial.Missing < best.Missing;
    }
    if (trial.CriticalPath != best.CriticalPath)
    {
        return trial.CriticalPath < best.CriticalPath;
    }
    if (trial.PeakBytes != best.PeakBytes)
    {
        return trial.PeakBytes < best.PeakBytes;
    }
    return trial.TransferBytes < best.TransferBytes;
}

bool BuildAssignment(const GraphTopology& topology,
                     const GraphEligibility& inventory,
                     GraphScheduleRequest request,
                     const GraphAssignments& owners,
                     GraphSchedule& inoutPlan,
                     GraphPlanFailure& outFailure) noexcept
{
    StaticArray<GraphPin, MAX_GRAPH_OPERATIONS> pins{};
    for (usize pass = 0; pass < inventory.PassCount; ++pass)
    {
        pins[pass] = {topology.Passes[pass].Name, owners[pass]};
    }
    request.Pins = {pins.GetData(), inventory.PassCount};
    return internal::BuildGraphSchedule(topology, inventory, request, inoutPlan, outFailure);
}

struct Search final
{
    const GraphTopology& Topology;
    const GraphEligibility& Inventory;
    const GraphScheduleRequest& Request;
    const GraphPlacementCosts& Costs;
    GraphPlacementReport& Report;
    GraphSchedule Best;

    bool Consider(const GraphAssignments& owners) noexcept
    {
        for (const GraphPlacementTrial& prior : Report.Trials)
        {
            if (prior.Owners == owners)
            {
                return true;
            }
        }
        if (Report.Trials.GetSize() == MAX_GRAPH_PLACEMENTS)
        {
            Report.IsTruncated = true;
            return false;
        }
        const uint32 index = static_cast<uint32>(Report.Trials.GetSize());
        if (Report.Trials.TryAdd(GraphPlacementTrial{}) == false)
        {
            Report.Failure = { .Error = GraphPlanError::Capacity };
            return false;
        }
        GraphPlacementTrial& trial = Report.Trials[index];
        trial.Owners = owners;
        trial.SingleOwner = owners[0];
        for (usize pass = 1; pass < Inventory.PassCount; ++pass)
        {
            if (owners[pass] != trial.SingleOwner)
            {
                trial.SingleOwner = GRAPH_ABSENT;
                break;
            }
        }
        GraphSchedule plan;
        if (BuildAssignment(Topology, Inventory, Request, owners, plan, trial.Failure) == false)
        {
            if (trial.Failure.Error == GraphPlanError::Capacity)
            {
                Report.Failure = trial.Failure;
                return false;
            }
            return true;
        }
        if (Score(plan, Costs, trial) == false)
        {
            trial.Failure.Error = GraphPlanError::Overflow;
            return true;
        }
        if (Report.Selected == GRAPH_ABSENT || IsBetter(trial, Report.Trials[Report.Selected]) == true)
        {
            Report.Selected = index;
            Best = core::Move(plan);
        }
        return true;
    }
};

uint32 FindOwner(uint32 mask, uint32 first) noexcept
{
    for (uint32 owner = first; owner < MAX_GRAPH_EXECUTORS; ++owner)
    {
        if ((mask & (uint32{1} << owner)) != 0)
        {
            return owner;
        }
    }
    return GRAPH_ABSENT;
}

uint32 ChooseFastest(const Search& search, const GraphPlacementDomain& domain, uint32 leader) noexcept
{
    const uint32 mask = domain.Allowed[leader];
    uint32 selected = GRAPH_ABSENT;
    uint64 best = 0;
    uint32 fewestMissing = 0;
    for (uint32 owner = FindOwner(mask, 0); owner != GRAPH_ABSENT; owner = FindOwner(mask, owner + 1))
    {
        uint64 total = 0;
        uint32 missing = 0;
        for (usize pass = leader; pass < search.Inventory.PassCount; ++pass)
        {
            if (domain.Leaders[pass] == leader)
            {
                const GraphPassCost cost = GetCost(search.Costs, static_cast<uint32>(pass), owner);
                if (cost.Source == GraphCostSource::Missing || TryAdd(total, cost.Nanoseconds, total) == false)
                {
                    ++missing;
                }
            }
        }
        if (selected == GRAPH_ABSENT || missing < fewestMissing || (missing == fewestMissing && total < best))
        {
            selected = owner;
            best = total;
            fewestMissing = missing;
        }
    }
    return selected;
}

void Enumerate(Search& inoutSearch, const GraphPlacementDomain& domain) noexcept
{
    const usize count = inoutSearch.Inventory.PassCount;
    GraphAssignments owners{};
    // Prefer each owner in turn everywhere legal, including every feasible single-owner control.
    for (uint32 owner = 0; owner < inoutSearch.Inventory.ExecutorCount; ++owner)
    {
        for (usize pass = 0; pass < count; ++pass)
        {
            const uint32 mask = domain.Allowed[domain.Leaders[pass]];
            owners[pass] = (mask & (uint32{1} << owner)) != 0 ? owner : FindOwner(mask, 0);
        }
        if (inoutSearch.Consider(owners) == false)
        {
            return;
        }
    }
    for (uint32 pass = 0; pass < count; ++pass)
    {
        const uint32 leader = domain.Leaders[pass];
        owners[pass] = leader == pass ? ChooseFastest(inoutSearch, domain, leader) : owners[leader];
    }
    if (inoutSearch.Consider(owners) == false)
    {
        return;
    }
    // Seed balanced layouts before a bounded mixed-radix walk of the remaining combinations.
    for (uint32 pass = 0; pass < count; ++pass)
    {
        const uint32 leader = domain.Leaders[pass];
        const uint32 mask = domain.Allowed[leader];
        const uint32 next = FindOwner(mask, static_cast<uint32>(leader % inoutSearch.Inventory.ExecutorCount));
        owners[pass] = next == GRAPH_ABSENT ? FindOwner(mask, 0) : next;
    }
    if (inoutSearch.Consider(owners) == false)
    {
        return;
    }
    for (usize pass = 0; pass < count; ++pass)
    {
        owners[pass] = FindOwner(domain.Allowed[domain.Leaders[pass]], 0);
    }
    while (inoutSearch.Consider(owners) == true)
    {
        bool hasNext = false;
        for (usize pass = 0; pass < count; ++pass)
        {
            const uint32 leader = domain.Leaders[pass];
            if (leader != pass)
            {
                owners[pass] = owners[leader];
            }
            else if (hasNext == false)
            {
                const uint32 next = FindOwner(domain.Allowed[leader], owners[pass] + 1);
                hasNext = next != GRAPH_ABSENT;
                owners[pass] = hasNext == true ? next : FindOwner(domain.Allowed[leader], 0);
            }
        }
        if (hasNext == false)
        {
            return;
        }
    }
}

bool AreCostsValid(const GraphEligibility& inventory, const GraphPlacementCosts& costs) noexcept
{
    if (costs.Passes.IsValid() == false ||
        (costs.Passes.IsEmpty() == false && costs.Passes.GetSize() != inventory.PassCount))
    {
        return false;
    }
    bool hasData = costs.Passes.IsEmpty() == false;
    for (usize owner = 0; owner < inventory.ExecutorCount; ++owner)
    {
        hasData = hasData == true || costs.QueueDelays[owner] != 0;
        for (const GraphLinkCost& link : costs.Links[owner])
        {
            if (link.Source > GraphCostSource::Measured)
            {
                return false;
            }
            hasData = hasData == true || link.Source != GraphCostSource::Missing;
        }
        for (const GraphPassCosts& row : costs.Passes)
        {
            if (row[owner].Source > GraphCostSource::Measured)
            {
                return false;
            }
        }
    }
    return costs.Identity == inventory.Identity || (hasData == false && costs.Identity == Sha256Digest{});
}
} // namespace

GraphPassCost GetGraphPassCost(const rhi::GpuPassTiming& sample, uint64 scopeIdentity) noexcept
{
    constexpr float64 UINT64_LIMIT = 0x1p64;
    const float64 duration = sample.Timing.DurationNanoseconds;
    if (scopeIdentity == 0 || sample.Scope.Identity != scopeIdentity || sample.Scope.LogicalPassCount != 1 ||
        sample.ScopePassIndex != 0 || sample.Timing.State != rhi::GpuTimingState::Available ||
        (duration > 0 && duration < UINT64_LIMIT) == false)
    {
        return {};
    }
    const uint64 whole = static_cast<uint64>(duration);
    return {whole + (static_cast<float64>(whole) < duration ? 1U : 0U), GraphCostSource::Measured};
}

bool internal::SelectGraphPlacement(const GraphTopology& topology,
                                    const GraphEligibility& inventory,
                                    GraphScheduleRequest request,
                                    const GraphPlacementCosts& costs,
                                    GraphSchedule& inoutSchedule,
                                    GraphPlacementReport& outReport) noexcept
{
    request.DefaultOwner = GRAPH_ABSENT;
    outReport = {};
    GraphPlacementDomain domain;
    if (ResolveGraphPlacement(topology, inventory, request, domain, outReport.Failure) == false)
    {
        return false;
    }
    if (AreCostsValid(inventory, costs) == false)
    {
        outReport.Failure = { .Error = GraphPlanError::InvalidPlan };
        return false;
    }
    Search search{topology, inventory, request, costs, outReport, {}};
    Enumerate(search, domain);
    if (outReport.Failure.Error != GraphPlanError::None)
    {
        outReport.Selected = GRAPH_ABSENT;
        return false;
    }
    if (outReport.Selected == GRAPH_ABSENT)
    {
        outReport.Failure = outReport.Trials[0].Failure;
        return false;
    }
    inoutSchedule = core::Move(search.Best);
    return true;
}

bool PlanAutomaticGraphSchedule(const GraphTopology& topology,
                                const GraphEligibility& inventory,
                                const GraphScheduleRequest& request,
                                const GraphPlacementCosts& costs,
                                GraphSchedule& inoutSchedule,
                                GraphPlacementReport& outReport) noexcept
{
    if (IsGraphInventoryCurrent(inventory, topology.Identity) == false)
    {
        outReport = {};
        outReport.Failure = { .Error = GraphPlanError::StaleInventory };
        return false;
    }
    return internal::SelectGraphPlacement(topology, inventory, request, costs, inoutSchedule, outReport);
}

bool ReplayGraphSchedule(const GraphTopology& topology,
                         const GraphEligibility& inventory,
                         const GraphScheduleRequest& request,
                         GraphSchedule& inoutSchedule,
                         GraphPlanFailure& outFailure) noexcept
{
    const GraphEligibility& prior = inoutSchedule.Inventory;
    outFailure = { .Error = GraphPlanError::StaleInventory };
    if (IsGraphInventoryCurrent(inventory, topology.Identity) == false || prior.Identity != inventory.Identity ||
        prior.ExecutorCount != inventory.ExecutorCount || prior.Presentation != inventory.Presentation ||
        prior.PassCount != inventory.PassCount || inoutSchedule.Passes.GetSize() != inventory.PassCount ||
        inoutSchedule.Order.GetSize() != inventory.PassCount || inoutSchedule.CanOverlap != request.CanOverlap)
    {
        return false;
    }
    GraphScheduleRequest current = request;
    current.DefaultOwner = GRAPH_ABSENT;
    GraphPlacementDomain domain;
    if (internal::ResolveGraphPlacement(topology, inventory, current, domain, outFailure) == false)
    {
        return false;
    }
    for (uint32 owner = 0; owner < inventory.ExecutorCount; ++owner)
    {
        if (prior.Executors[owner].Device != inventory.Executors[owner].Device ||
            prior.Executors[owner].IsCpu != inventory.Executors[owner].IsCpu ||
            prior.Executors[owner].Backend != inventory.Executors[owner].Backend ||
            prior.Executors[owner].Adapter != inventory.Executors[owner].Adapter ||
            prior.Executors[owner].Enabled.HasShaderFloat64 != inventory.Executors[owner].Enabled.HasShaderFloat64 ||
            inoutSchedule.Generations[owner] != current.Owners[owner].Generation)
        {
            outFailure = { .Error = GraphPlanError::StaleInventory, .Owner = owner };
            return false;
        }
    }
    GraphAssignments owners{};
    for (uint32 pass = 0; pass < inventory.PassCount; ++pass)
    {
        const uint32 owner = inoutSchedule.Passes[pass].Owner;
        if (prior.Operations[pass] != inventory.Operations[pass] || prior.Decisions[pass] != inventory.Decisions[pass])
        {
            outFailure = { .Error = GraphPlanError::StaleInventory, .Pass = pass };
            return false;
        }
        if (owner >= inventory.ExecutorCount || (domain.Allowed[domain.Leaders[pass]] & (uint32{1} << owner)) == 0)
        {
            outFailure = { .Error = GraphPlanError::ConflictingPin, .Pass = pass, .Owner = owner };
            return false;
        }
        owners[pass] = owner;
    }
    GraphSchedule next;
    if (BuildAssignment(topology, inventory, current, owners, next, outFailure) == false)
    {
        return false;
    }
    for (uint32 slot = 0; slot < inventory.PassCount; ++slot)
    {
        if (next.Order[slot] != inoutSchedule.Order[slot])
        {
            outFailure = { .Error = GraphPlanError::InvalidPlan, .Pass = next.Order[slot] };
            return false;
        }
    }
    inoutSchedule = core::Move(next);
    return true;
}
} // namespace ludus::graphics::renderer
