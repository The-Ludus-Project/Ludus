#include "internal/graph_schedule.hpp"
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using PassMasks = StaticArray<GraphPassSet, MAX_GRAPH_OPERATIONS>;
using Positions = StaticArray<uint32, MAX_GRAPH_OPERATIONS>;

void ResolveIntervals(const GraphScheduleRequest& request, GraphSchedule& inoutPlan, PassMasks& outAncestors) noexcept
{
    Positions position{};
    const uint32 end = static_cast<uint32>(inoutPlan.Order.GetSize() - 1);
    for (uint32 slot = 0; slot < inoutPlan.Order.GetSize(); ++slot)
    {
        const uint32 pass = inoutPlan.Order[slot];
        position[pass] = slot;
        GraphPassSet& ancestors = outAncestors[pass];
        ancestors = inoutPlan.Passes[pass].Waits;
        for (usize prior = 0; prior < slot; ++prior)
        {
            const uint32 before = inoutPlan.Order[prior];
            if (ancestors.IsSet(before) == true)
            {
                ancestors |= outAncestors[before];
            }
        }
    }
    for (GraphResidentCopy& copy : inoutPlan.Copies)
    {
        copy.Alias = request.Aliases.IsEmpty() == true ? 0 : request.Aliases[copy.Resource];
        copy.First = copy.Source != GRAPH_ABSENT ? end : (copy.Producer == GRAPH_ABSENT ? 0 : position[copy.Producer]);
        copy.Last = copy.IsRetained == true ? end : (copy.Producer == GRAPH_ABSENT ? 0 : position[copy.Producer]);
        for (uint32 pass = 0; pass < inoutPlan.Passes.GetSize(); ++pass)
        {
            if (copy.Readers.IsSet(pass) == false)
            {
                continue;
            }
            if (position[pass] < copy.First)
            {
                copy.First = position[pass];
            }
            if (position[pass] > copy.Last)
            {
                copy.Last = position[pass];
            }
        }
        if (copy.Source != GRAPH_ABSENT)
        {
            GraphResidentCopy& source = inoutPlan.Copies[copy.Source];
            source.RemoteReaders |= copy.Readers;
            if (source.Last < copy.First)
            {
                source.Last = copy.First;
            }
        }
    }
}

bool EndsBefore(const GraphResidentCopy& first,
                const GraphResidentCopy& second,
                const GraphSchedule& plan,
                const PassMasks& ancestors) noexcept
{
    if (first.Last >= second.First || first.IsRetained == true)
    {
        return false;
    }
    if (plan.CanOverlap == false)
    {
        return true;
    }
    // An incoming copy can start immediately after its source, even before its first reader.
    if (second.Producer == GRAPH_ABSENT)
    {
        return false;
    }
    const GraphPassSet& before = ancestors[second.Producer];
    if ((first.Readers & ~before).IsAnySet() == true ||
        (first.Producer != GRAPH_ABSENT && before.IsSet(first.Producer) == false))
    {
        return false;
    }
    return (first.RemoteReaders & ~before).IsNoneSet();
}

bool CheckAliases(const GraphTopology& topology,
                  const GraphSchedule& plan,
                  const PassMasks& ancestors,
                  GraphPlanFailure& outFailure) noexcept
{
    for (usize index = 0; index < plan.Copies.GetSize(); ++index)
    {
        const GraphResidentCopy& copy = plan.Copies[index];
        if (copy.Alias == 0)
        {
            continue;
        }
        const GraphStorageDescription& layout = topology.Resources[copy.Resource];
        for (usize prior = 0; prior < index; ++prior)
        {
            const GraphResidentCopy& other = plan.Copies[prior];
            if (copy.Owner != other.Owner || copy.Alias != other.Alias)
            {
                continue;
            }
            const GraphStorageDescription& previous = topology.Resources[other.Resource];
            if (copy.RowPitch != other.RowPitch || layout.Format != previous.Format ||
                layout.ElementBytes != previous.ElementBytes || layout.Width != previous.Width ||
                layout.Height != previous.Height ||
                (EndsBefore(other, copy, plan, ancestors) == false &&
                 EndsBefore(copy, other, plan, ancestors) == false))
            {
                outFailure =
                {
                    .Error = GraphPlanError::Alias,
                    .Pass = plan.Order[copy.First],
                    .Resource = copy.Resource,
                    .Owner = copy.Owner,
                };
                return false;
            }
        }
    }
    return true;
}

bool Charge(uint64 bytes,
            uint64& inoutCurrent,
            uint64& inoutPeak,
            uint64 limit,
            GraphPlanFailure& inoutFailure) noexcept
{
    if (TryAdd(inoutCurrent, bytes, inoutCurrent) == false)
    {
        inoutFailure.Error = GraphPlanError::Overflow;
        return false;
    }
    if (inoutCurrent > limit)
    {
        inoutFailure.Error = GraphPlanError::Budget;
        return false;
    }
    if (inoutPeak < inoutCurrent)
    {
        inoutPeak = inoutCurrent;
    }
    return true;
}

struct Reservation final
{
    const GraphScheduleRequest& Request;
    const GraphEligibility& Inventory;
    GraphPeakStorage& Peak;
    GraphPlanFailure& Failure;
    GraphPeakStorage Current{};

    bool ChargeOwner(uint32 owner, uint64 bytes) noexcept
    {
        Failure.Owner = owner;
        const GraphOwnerLimits& limits = Request.Owners[owner];
        // Conservatively charge scratch and staging to the same ceiling as resident storage.
        const GraphExecutor& executor = Inventory.Executors[owner];
        const uint64 deviceBytes = executor.Profile.Storage.ResourceBytes;
        const uint64 limit = executor.IsCpu == false && deviceBytes < limits.Bytes ? deviceBytes : limits.Bytes;
        if (Charge(bytes, Current.Owners[owner], Peak.Owners[owner], limit, Failure) == false)
        {
            return false;
        }
        const uint32 heap = limits.Heap;
        return heap == GRAPH_ABSENT ||
               Charge(bytes, Current.Heaps[heap], Peak.Heaps[heap], Request.Heaps[heap], Failure) == true;
    }
};

bool IsCompletionValid(const GraphSchedule& plan, GraphCompletion completion, uint32 owner) noexcept
{
    return completion.Frame == plan.Frame.Frame && completion.Owner == owner &&
           completion.Generation == plan.Generations[owner] && completion.Ordinal != 0;
}
} // namespace

bool internal::ReserveGraphStorage(const GraphTopology& topology,
                                   const GraphScheduleRequest& request,
                                   GraphSchedule& inoutSchedule,
                                   GraphPlanFailure& outFailure) noexcept
{
    PassMasks ancestors;
    ResolveIntervals(request, inoutSchedule, ancestors);
    if (request.Aliases.IsEmpty() == false && CheckAliases(topology, inoutSchedule, ancestors, outFailure) == false)
    {
        return false;
    }

    // Serial reservations sweep the inclusive intervals. Concurrent plans reserve all private
    // allocations and every in-flight route up front, sharing only proven disjoint aliases.
    for (uint32 slot = 0; slot < inoutSchedule.Order.GetSize(); ++slot)
    {
        Reservation reservation{request, inoutSchedule.Inventory, inoutSchedule.Peak, outFailure};
        const uint32 pass = inoutSchedule.Order[slot];
        for (uint32 index = 0; index < inoutSchedule.Passes.GetSize(); ++index)
        {
            if (index != pass && request.CanOverlap == false)
            {
                continue;
            }
            outFailure = { .Pass = index };
            const GraphScheduledPass& operation = inoutSchedule.Passes[index];
            if (reservation.ChargeOwner(operation.Owner, operation.Scratch) == false)
            {
                return false;
            }
        }
        for (usize index = 0; index < inoutSchedule.Copies.GetSize(); ++index)
        {
            const GraphResidentCopy& copy = inoutSchedule.Copies[index];
            if (request.CanOverlap == false && (slot < copy.First || slot > copy.Last))
            {
                continue;
            }
            outFailure = { .Pass = inoutSchedule.Order[copy.First], .Resource = copy.Resource, .Owner = copy.Owner };
            bool isShared = false;
            if (request.CanOverlap == true && copy.Alias != 0)
            {
                for (usize prior = 0; prior < index; ++prior)
                {
                    const GraphResidentCopy& other = inoutSchedule.Copies[prior];
                    if (other.Owner == copy.Owner && other.Alias == copy.Alias)
                    {
                        isShared = true;
                        break;
                    }
                }
            }
            if (isShared == false && reservation.ChargeOwner(copy.Owner, copy.Bytes) == false)
            {
                return false;
            }
            if (copy.Source == GRAPH_ABSENT || (request.CanOverlap == false && slot != copy.First))
            {
                continue;
            }
            const GraphResidentCopy& source = inoutSchedule.Copies[copy.Source];
            if (Charge(copy.StagingBytes,
                       reservation.Current.Staging,
                       reservation.Peak.Staging,
                       request.StagingBytes,
                       outFailure) == false ||
                (copy.Route != GraphRoute::Upload && reservation.ChargeOwner(source.Owner, source.Bytes) == false) ||
                (copy.Route != GraphRoute::Readback && reservation.ChargeOwner(copy.Owner, copy.Bytes) == false))
            {
                return false;
            }
        }
        if (request.CanOverlap == true)
        {
            break;
        }
    }
    return true;
}

bool GraphResidency::Begin(const GraphSchedule& schedule) noexcept
{
    if (schedule.Digest == Sha256Digest{})
    {
        return false;
    }
    Array<GraphCopyProgress> progress;
    if (progress.TryResize(schedule.Copies.GetSize()) == false)
    {
        return false;
    }
    for (usize index = 0; index < schedule.Copies.GetSize(); ++index)
    {
        const GraphResidentCopy& copy = schedule.Copies[index];
        if (copy.Producer == GRAPH_ABSENT && copy.Source == GRAPH_ABSENT)
        {
            progress[index].Completion = copy.Revision;
        }
    }
    mDigest = schedule.Digest;
    mCompleted = {};
    mProgress = core::Move(progress);
    return true;
}

bool GraphResidency::IsReady(const GraphSchedule& schedule, uint32 pass) const noexcept
{
    if (mDigest != schedule.Digest || pass >= schedule.Passes.GetSize() || mCompleted.IsSet(pass) == true ||
        (schedule.Passes[pass].Waits & ~mCompleted).IsAnySet() == true ||
        (schedule.CanOverlap == false && schedule.Order[mCompleted.CountSet()] != pass))
    {
        return false;
    }
    for (const GraphScheduledUse& use : schedule.Uses)
    {
        if (use.Pass == pass && use.Input != GRAPH_ABSENT && mProgress[use.Input].Completion == 0)
        {
            return false;
        }
    }
    return true;
}

bool GraphResidency::CompletePass(const GraphSchedule& schedule, uint32 pass, GraphCompletion completion) noexcept
{
    if (IsReady(schedule, pass) == false ||
        IsCompletionValid(schedule, completion, schedule.Passes[pass].Owner) == false)
    {
        return false;
    }
    // Compare only ordinals on this owner. Ready inputs store a revision instead.
    for (const GraphScheduledUse& use : schedule.Uses)
    {
        if (use.Pass == pass && use.Input != GRAPH_ABSENT)
        {
            const GraphResidentCopy& input = schedule.Copies[use.Input];
            if ((input.Producer != GRAPH_ABSENT || input.Source != GRAPH_ABSENT) &&
                completion.Ordinal < mProgress[use.Input].Completion)
            {
                return false;
            }
        }
    }
    for (const GraphScheduledUse& use : schedule.Uses)
    {
        if (use.Pass == pass && use.Output != GRAPH_ABSENT)
        {
            mProgress[use.Output].Completion = completion.Ordinal;
        }
    }
    mCompleted.Set(pass);
    return true;
}

bool GraphResidency::CompleteTransfer(const GraphSchedule& schedule,
                                      uint32 copy,
                                      GraphCompletion source,
                                      GraphCompletion destination) noexcept
{
    if (schedule.Digest != mDigest || copy >= mProgress.GetSize() || mProgress[copy].Completion != 0)
    {
        return false;
    }
    const GraphResidentCopy& target = schedule.Copies[copy];
    if (target.Source == GRAPH_ABSENT || mProgress[target.Source].Completion == 0 ||
        (target.Producer != GRAPH_ABSENT && source.Ordinal < mProgress[target.Source].Completion) ||
        (schedule.CanOverlap == false && target.First != mCompleted.CountSet()) ||
        IsCompletionValid(schedule, source, schedule.Copies[target.Source].Owner) == false ||
        IsCompletionValid(schedule, destination, target.Owner) == false)
    {
        return false;
    }
    mProgress[copy] = { .Completion = destination.Ordinal, .SourceCompletion = source.Ordinal };
    return true;
}

GraphCopyProgress GraphResidency::GetProgress(const GraphSchedule& schedule, uint32 copy) const noexcept
{
    return mDigest == schedule.Digest && copy < mProgress.GetSize() ? mProgress[copy] : GraphCopyProgress{};
}

bool GraphResidency::CanRelease(const GraphSchedule& schedule, uint32 copy) const noexcept
{
    if (GetProgress(schedule, copy).Completion == 0 || schedule.Copies[copy].IsRetained == true ||
        (schedule.Copies[copy].Readers & ~mCompleted).IsAnySet() == true)
    {
        return false;
    }
    for (usize index = 0; index < schedule.Copies.GetSize(); ++index)
    {
        if (schedule.Copies[index].Source == copy && mProgress[index].Completion == 0)
        {
            return false;
        }
    }
    return true;
}

bool GraphResidency::CanPublish(const GraphSchedule& schedule, const GraphFrameIdentity& frame) const noexcept
{
    return mDigest != Sha256Digest{} && mDigest == schedule.Digest && frame == schedule.Frame &&
           mCompleted.CountSet() == schedule.Passes.GetSize() &&
           IsGraphInventoryCurrent(schedule.Inventory, schedule.Inventory.Identity) == true;
}
} // namespace ludus::graphics::renderer
