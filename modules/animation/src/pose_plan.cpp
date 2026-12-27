#include <ludus/animation/pose_plan.hpp>

#include "internal/pose_plan.hpp"
#include "internal/storage.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::animation
{
namespace
{
using namespace detail;
namespace math = foundation::math;

bool Precedes(const Program& code, const Edge& candidate, const Edge& current) noexcept
{
    if (candidate.From != current.From)
    {
        return code.States[candidate.From].Depth < code.States[current.From].Depth;
    }
    if (candidate.Rule.Priority != current.Rule.Priority)
    {
        return candidate.Rule.Priority < current.Rule.Priority;
    }
    return candidate.Rule.Id < current.Rule.Id;
}

const Edge* SelectTransition(const Program& code, const Frame& live, BorrowedView<const bool> inputs) noexcept
{
    const Edge* winnerOrNull = nullptr;
    for (const Edge& edge : code.Edges)
    {
        if (inputs[edge.Rule.InputIndex] == true && live.Elapsed[edge.From] >= edge.Rule.ExitSeconds &&
            code.States[live.Leaf].Contains(edge.From) == true &&
            (winnerOrNull == nullptr || Precedes(code, edge, *winnerOrNull) == true))
        {
            winnerOrNull = &edge;
        }
    }
    return winnerOrNull;
}

bool SelectPath(const Program& code,
                const Frame& live,
                const Edge* winnerOrNull,
                float64 delta,
                Frame& outNext) noexcept
{
    outNext.TransitionId = winnerOrNull == nullptr ? 0 : winnerOrNull->Rule.Id;
    outNext.Leaf = winnerOrNull == nullptr ? live.Leaf : winnerOrNull->To;
    outNext.ExitCount = 0;
    outNext.EntryCount = 0;
    const usize oldDepth = code.States[live.Leaf].Depth;
    const usize depth = code.States[outNext.Leaf].Depth;
    for (usize index = outNext.Leaf; index != NO_STATE; index = code.States[index].Parent)
    {
        const State& state = code.States[index];
        outNext.Path[state.Depth] = state.Id;
        const bool wasActive = state.Depth <= oldDepth && live.Path[state.Depth] == state.Id;
        outNext.Elapsed[index] = wasActive == true ? live.Elapsed[index] + delta : delta;
        if (math::IsFinite(outNext.Elapsed[index]) == false)
        {
            return false;
        }
    }
    usize shared = 0;
    while (shared <= depth && shared <= oldDepth && live.Path[shared] == outNext.Path[shared])
    {
        ++shared;
    }
    for (usize index = oldDepth + 1; index > shared; --index)
    {
        outNext.Exited[outNext.ExitCount++] = live.Path[index - 1];
    }
    for (usize index = shared; index <= depth; ++index)
    {
        outNext.Entered[outNext.EntryCount++] = outNext.Path[index];
    }
    outNext.Source = winnerOrNull == nullptr ? live.Source : live.Leaf;
    outNext.HasSnapshot = winnerOrNull == nullptr ? live.HasSnapshot : live.Source != NO_STATE;
    outNext.FadeDuration = winnerOrNull == nullptr ? live.FadeDuration : winnerOrNull->Rule.DurationSeconds;
    outNext.FadeElapsed = winnerOrNull == nullptr ? live.FadeElapsed + delta : delta;
    if (outNext.FadeElapsed >= outNext.FadeDuration)
    {
        outNext.Source = NO_STATE;
        outNext.HasSnapshot = false;
        outNext.FadeElapsed = 0;
        outNext.FadeDuration = 0;
        outNext.Weight = 1;
    }
    else
    {
        outNext.Weight = static_cast<float32>(outNext.FadeElapsed / outNext.FadeDuration);
    }
    return true;
}

AnimationStatus AdvancePlayers(PosePlanStorage& inoutStorage, BorrowedView<const Clip> clips, float64 delta) noexcept
{
    Frame& next = inoutStorage.GetNext();
    Program& code = inoutStorage.Code;
    const State& target = code.States[next.Leaf];
    const uint64 retained = next.Source == NO_STATE || next.HasSnapshot == true ? 0 : code.States[next.Source].Players;
    next.EventCount = 0;
    next.RootDelta = {};
    for (usize index = 0; index < clips.GetSize(); ++index)
    {
        const uint64 bit = uint64{1} << index;
        ClipPlayer& player = next.Players[index];
        player = inoutStorage.GetLive().Players[index];
        if (((target.Players | retained) & bit) == 0)
        {
            player.Stop();
            continue;
        }
        Binding& binding = code.Bindings[index];
        if (player.IsActive() == false)
        {
            const uint64 activation = player.GetActivationId() + 1;
            if (activation == 0)
            {
                return AnimationStatus::OutOfRange;
            }
            const AnimationStatus status = TryActivateClipPlayer(
                clips[index],
                {binding.Settings.Id, activation, binding.Settings.StartSeconds, binding.Settings.Rate},
                player);
            if (status != AnimationStatus::Success)
            {
                return status;
            }
        }
        const bool shouldDeliver = (target.Players & bit) != 0;
        BorrowedView<ClipEvent> events{inoutStorage.Muted.GetData(), inoutStorage.Muted.GetSize()};
        if (shouldDeliver == true && next.Events.GetSize() != 0)
        {
            events = {next.Events.GetData() + next.EventCount, next.Events.GetSize() - next.EventCount};
        }
        ClipAdvanceResult result;
        AnimationStatus status = TryAdvanceClipPlayer(clips[index], delta, events, player, result);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
        if (shouldDeliver == true)
        {
            next.EventCount += result.EventCount;
        }
        if (index == target.Root)
        {
            next.RootDelta = result.RootDelta;
        }
        status = TrySampleClip(clips[index], player.GetTimeSeconds(), binding.Sample);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
    }
    return AnimationStatus::Success;
}
} // namespace

AnimationStatus PosePlan::TryStage(foundation::BorrowedView<const Clip> clips,
                                   foundation::BorrowedView<const bool> inputs,
                                   foundation::float64 deltaSeconds) noexcept
{
    if (mStorage.Get() == nullptr)
    {
        return AnimationStatus::InvalidArgument;
    }
    detail::PosePlanStorage& storage = *mStorage;
    storage.HasCandidate = false;
    if (clips.IsValid() == false || clips.GetSize() != storage.Code.Bindings.GetSize() || inputs.IsValid() == false ||
        inputs.GetSize() != storage.Code.InputCount || foundation::math::IsFinite(deltaSeconds) == false ||
        deltaSeconds < 0)
    {
        return AnimationStatus::InvalidArgument;
    }
    for (foundation::usize index = 0; index < clips.GetSize(); ++index)
    {
        if (clips[index].IsPrepared() == false ||
            clips[index].GetFingerprint() != storage.Code.Bindings[index].Generation)
        {
            return AnimationStatus::IncompatibleClip;
        }
    }
    const detail::Edge* winnerOrNull = SelectTransition(storage.Code, storage.GetLive(), inputs);
    if (SelectPath(storage.Code, storage.GetLive(), winnerOrNull, deltaSeconds, storage.GetNext()) == false)
    {
        return AnimationStatus::OutOfRange;
    }
    AnimationStatus status = AdvancePlayers(storage, clips, deltaSeconds);
    if (status == AnimationStatus::Success)
    {
        const LocalPose& snapshot = winnerOrNull == nullptr ? storage.Snapshot : storage.GetLive().Pose;
        status = detail::EvaluateLayers(storage.Code, snapshot, storage.GetNext());
    }
    // Both recycled poses belong to one revision sequence, including discarded stages. Otherwise
    // FK from the previous buffer could appear current after a swap.
    storage.HasCandidate = status == AnimationStatus::Success;
    if (storage.HasCandidate == true)
    {
        storage.GetNext().Pose.mStorage->Revision = ++storage.Revision;
    }
    return status;
}

bool PosePlan::Commit() noexcept
{
    if (mStorage.Get() == nullptr || mStorage->HasCandidate == false)
    {
        return false;
    }
    detail::PosePlanStorage& storage = *mStorage;
    // An interrupted fade retains exactly the previously published composition. Recycle the old
    // snapshot as scratch only now, since the enclosing simulation may discard the candidate.
    if (storage.GetNext().TransitionId != 0 && storage.GetNext().HasSnapshot == true)
    {
        LocalPose spare = foundation::Move(storage.Snapshot);
        storage.Snapshot = foundation::Move(storage.GetLive().Pose);
        storage.GetLive().Pose = foundation::Move(spare);
    }
    storage.Published = 1 - storage.Published;
    storage.HasCandidate = false;
    return true;
}

const LocalPose* PosePlan::GetCandidateOrNull() const noexcept
{
    return mStorage.Get() != nullptr && mStorage->HasCandidate == true ? &mStorage->GetNext().Pose : nullptr;
}

const LocalPose* PosePlan::GetPoseOrNull() const noexcept
{
    return mStorage.Get() == nullptr ? nullptr : &mStorage->GetLive().Pose;
}

PoseTrace PosePlan::GetTrace() const noexcept
{
    if (mStorage.Get() == nullptr)
    {
        return {};
    }
    const detail::Frame& frame = mStorage->GetLive();
    const detail::Program& code = mStorage->Code;
    const foundation::usize root = code.States[frame.Leaf].Root;
    return
    {
        .Path = {frame.Path.GetData(), mStorage->Code.States[frame.Leaf].Depth + 1},
        .Exited = {frame.Exited.GetData(), frame.ExitCount},
        .Entered = {frame.Entered.GetData(), frame.EntryCount},
        .Players = {frame.Players.GetData(), mStorage->Code.Bindings.GetSize()},
        .Events = {frame.Events.GetData(), frame.EventCount},
        .RootPlayerId = root == detail::NO_PLAYER ? 0 : code.Bindings[root].Settings.Id,
        .RootDelta = frame.RootDelta,
        .TransitionId = frame.TransitionId,
        .DestinationWeight = frame.Weight,
        .RotationFallbacks = frame.RotationFallbacks,
    };
}

foundation::BorrowedView<const PoseInstruction> PosePlan::GetInstructions() const noexcept
{
    if (mStorage.Get() == nullptr)
    {
        return {};
    }
    return {mStorage->Code.Instructions.GetData(), mStorage->Code.Instructions.GetSize()};
}

PosePlanCapacity PosePlan::GetCapacity() const noexcept
{
    return mStorage.Get() == nullptr ? PosePlanCapacity{} : mStorage->Code.Capacity;
}
} // namespace ludus::animation
