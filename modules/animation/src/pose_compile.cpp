#include <ludus/animation/pose_plan.hpp>

#include "internal/pose_plan.hpp"
#include "internal/storage.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <new>

namespace ludus::animation
{
namespace
{
using namespace detail;
namespace math = foundation::math;

bool IsWeight(float32 value) noexcept
{
    return math::IsFinite(value) == true && value >= 0 && value <= 1;
}

bool IsTime(float64 seconds) noexcept
{
    return math::IsFinite(seconds) == true && seconds >= 0;
}

usize FindState(const Program& program, uint64 id) noexcept
{
    for (usize index = 0; index < program.States.GetSize(); ++index)
    {
        if (program.States[index].Id == id)
        {
            return index;
        }
    }
    return NO_STATE;
}

usize FindPlayer(const Program& program, uint64 id) noexcept
{
    for (usize index = 0; index < program.Bindings.GetSize(); ++index)
    {
        if (program.Bindings[index].Settings.Id == id)
        {
            return index;
        }
    }
    return NO_PLAYER;
}

AnimationStatus
Reserve(const Skeleton& skeleton, const PoseProgram& source, usize operations, PosePlanStorage& outStorage) noexcept
{
    Program& code = outStorage.Code;
    code.InputCount = source.InputCount;
    if (TryAllocateArray(source.Players.GetSize(), code.Bindings) == false ||
        TryAllocateArray(source.States.GetSize(), code.States) == false ||
        TryAllocateArray(source.Transitions.GetSize(), code.Edges) == false ||
        TryAllocateArray(operations, code.Instructions) == false ||
        TryAllocateArray(operations, code.References) == false ||
        TryAllocateArray(operations * skeleton.GetJointCount(), code.Weights) == false ||
        TryAllocateArray(source.EventCapacity, outStorage.GetLive().Events) == false ||
        TryAllocateArray(source.EventCapacity, outStorage.GetNext().Events) == false ||
        TryAllocateArray(source.EventCapacity, outStorage.Muted) == false ||
        TryPrepareLocalPose(skeleton, code.Rest) != AnimationStatus::Success ||
        TryPrepareLocalPose(skeleton, outStorage.GetLive().Pose) != AnimationStatus::Success ||
        TryPrepareLocalPose(skeleton, outStorage.GetNext().Pose) != AnimationStatus::Success ||
        TryPrepareLocalPose(skeleton, outStorage.Snapshot) != AnimationStatus::Success)
    {
        return AnimationStatus::OutOfMemory;
    }
    return AnimationStatus::Success;
}

AnimationStatus BindPlayers(const Skeleton& skeleton,
                            BorrowedView<const Clip> clips,
                            const PoseProgram& source,
                            Program& outCode,
                            PoseDiagnostic& outDiagnostic) noexcept
{
    for (usize index = 0; index < clips.GetSize(); ++index)
    {
        const PosePlayer& player = source.Players[index];
        outDiagnostic = {PoseField::Player, player.Id};
        if (player.Id == 0 || FindPlayer(outCode, player.Id) != NO_PLAYER || IsTime(player.StartSeconds) == false ||
            player.StartSeconds > clips[index].GetDurationSeconds() || math::IsFinite(player.Rate) == false ||
            clips[index].IsPrepared() == false)
        {
            return AnimationStatus::InvalidArgument;
        }
        if (clips[index].GetSkeletonCompatibility() != skeleton.GetCompatibility())
        {
            return AnimationStatus::IncompatibleSkeleton;
        }
        Binding& binding = outCode.Bindings[index];
        binding.Settings = player;
        binding.Generation = clips[index].GetFingerprint();
        if (TryPrepareLocalPose(skeleton, binding.Sample) != AnimationStatus::Success)
        {
            return AnimationStatus::OutOfMemory;
        }
    }
    return AnimationStatus::Success;
}

AnimationStatus CompileLayer(const Skeleton& skeleton,
                             BorrowedView<const Clip> clips,
                             const PoseLayer& layer,
                             State& inoutState,
                             Program& inoutCode,
                             PoseDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {PoseField::Layer, layer.Id};
    const usize slot = FindPlayer(inoutCode, layer.PlayerId);
    const usize index = inoutState.End;
    if (slot == NO_PLAYER || layer.Id == 0 || IsWeight(layer.Weight) == false ||
        (layer.Operation != PoseOperation::Base && layer.Operation != PoseOperation::Override &&
         layer.Operation != PoseOperation::AddLocal) ||
        (layer.Operation == PoseOperation::Base && index != inoutState.BaseEnd))
    {
        return AnimationStatus::InvalidArgument;
    }
    for (usize prior = 0; prior < index; ++prior)
    {
        if (inoutCode.Instructions[prior].LayerId == layer.Id)
        {
            return AnimationStatus::InvalidArgument;
        }
    }
    inoutCode.Instructions[index] = {inoutState.Id, layer.Id, slot, layer.Operation};
    inoutState.Players |= uint64{1} << slot;
    ++inoutState.End;
    if (layer.Operation == PoseOperation::Base)
    {
        ++inoutState.BaseEnd;
    }
    if (layer.ReferencePlayerId != 0)
    {
        const usize referenceSlot = FindPlayer(inoutCode, layer.ReferencePlayerId);
        if (layer.Operation != PoseOperation::AddLocal || referenceSlot == NO_PLAYER ||
            IsTime(layer.ReferenceSeconds) == false ||
            layer.ReferenceSeconds > clips[referenceSlot].GetDurationSeconds())
        {
            return AnimationStatus::InvalidArgument;
        }
        LocalPose& reference = inoutCode.References[index];
        if (TryPrepareLocalPose(skeleton, reference) != AnimationStatus::Success)
        {
            return AnimationStatus::OutOfMemory;
        }
        const AnimationStatus status = TrySampleClip(clips[referenceSlot], layer.ReferenceSeconds, reference);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
    }

    outDiagnostic = {PoseField::Mask, layer.Id};
    const usize count = skeleton.GetJointCount();
    if (layer.Mask.IsValid() == false || layer.Mask.GetSize() > DEFAULT_SKELETON_MAX_JOINTS)
    {
        return AnimationStatus::InvalidArgument;
    }
    float32* weights = inoutCode.Weights.GetData() + index * count;
    for (usize joint = 0; joint < count; ++joint)
    {
        weights[joint] = layer.Mask.IsEmpty() == true ? layer.Weight : 0;
    }
    for (const PoseMaskEntry& entry : layer.Mask)
    {
        foundation::uint32 start = 0;
        if (IsWeight(entry.Weight) == false ||
            skeleton.TryFindJointIndex(entry.JointId, start) != AnimationStatus::Success)
        {
            return AnimationStatus::InvalidArgument;
        }
        const usize end = entry.ShouldIncludeDescendants == true ? skeleton.GetJoints()[start].SubtreeEnd : start + 1;
        for (usize joint = start; joint < end; ++joint)
        {
            weights[joint] = layer.Weight * entry.Weight;
        }
    }
    if (layer.Operation == PoseOperation::AddLocal)
    {
        // Sampling expands absent tracks to rest. Keep them distinct from explicit rest keys
        // before subtracting a reference frame from a different clip.
        StaticArray<bool, DEFAULT_SKELETON_MAX_JOINTS> tracked{};
        for (const uint64 id : clips[slot].GetTrackJointIds())
        {
            foundation::uint32 joint = 0;
            if (skeleton.TryFindJointIndex(id, joint) != AnimationStatus::Success)
            {
                return AnimationStatus::InvalidJointId;
            }
            tracked[joint] = true;
        }
        for (usize joint = 0; joint < count; ++joint)
        {
            if (tracked[joint] == false)
            {
                weights[joint] = 0;
            }
        }
    }
    return AnimationStatus::Success;
}

AnimationStatus CompileStates(const Skeleton& skeleton,
                              BorrowedView<const Clip> clips,
                              const PoseProgram& source,
                              Program& inoutCode,
                              PoseDiagnostic& outDiagnostic) noexcept
{
    usize offset = 0;
    for (usize index = 0; index < source.States.GetSize(); ++index)
    {
        const PoseState& authored = source.States[index];
        outDiagnostic = {PoseField::State, authored.Id};
        if (authored.Id == 0 || FindState(inoutCode, authored.Id) != NO_STATE)
        {
            return AnimationStatus::InvalidHierarchy;
        }
        State& state = inoutCode.States[index];
        state.Path = uint64{1} << index;
        if (authored.ParentId != 0)
        {
            state.Parent = FindState(inoutCode, authored.ParentId);
            if (state.Parent == NO_STATE || inoutCode.States[state.Parent].Players != 0)
            {
                return AnimationStatus::InvalidHierarchy;
            }
            state.Path |= inoutCode.States[state.Parent].Path;
            state.Depth = inoutCode.States[state.Parent].Depth + 1;
        }
        state.Id = authored.Id;
        state.First = offset;
        state.BaseEnd = offset;
        state.End = offset;
        for (const PoseLayer& layer : authored.Layers)
        {
            const AnimationStatus status = CompileLayer(skeleton, clips, layer, state, inoutCode, outDiagnostic);
            if (status != AnimationStatus::Success)
            {
                return status;
            }
        }
        offset = state.End;
        if (authored.RootPlayerId != 0)
        {
            outDiagnostic = {PoseField::State, authored.Id};
            for (usize layer = state.First; layer < state.BaseEnd; ++layer)
            {
                const usize player = inoutCode.Instructions[layer].PlayerIndex;
                if (inoutCode.Bindings[player].Settings.Id == authored.RootPlayerId)
                {
                    state.Root = player;
                }
            }
            if (state.Root == NO_PLAYER)
            {
                return AnimationStatus::InvalidArgument;
            }
        }
    }
    return AnimationStatus::Success;
}

void RecordPeak(uint64 players, PosePlanCapacity& inoutCapacity) noexcept
{
    usize count = 0;
    while (players != 0)
    {
        players &= players - 1;
        ++count;
    }
    if (count > inoutCapacity.ActivePlayers)
    {
        inoutCapacity.ActivePlayers = count;
    }
}

// Expand parent rules onto descendant leaves. Two transitive closures check structural reachability
// and potential zero-time cycles independently of the runtime input values.
bool ValidateGraph(const Program& code,
                   usize initial,
                   PosePlanCapacity& outCapacity,
                   PoseDiagnostic& outDiagnostic) noexcept
{
    constexpr usize MASK_BITS = 64;
    static_assert(MAX_PLAN_STATES <= MASK_BITS && MAX_PLAN_PLAYERS <= MASK_BITS);
    StaticArray<uint64, MAX_PLAN_STATES> reachable{};
    StaticArray<uint64, MAX_PLAN_STATES> immediate{};
    const usize count = code.States.GetSize();
    for (usize leaf = 0; leaf < count; ++leaf)
    {
        if (code.States[leaf].Players == 0)
        {
            continue;
        }
        RecordPeak(code.States[leaf].Players, outCapacity);
        for (const Edge& edge : code.Edges)
        {
            if (code.States[leaf].Contains(edge.From) == true)
            {
                reachable[leaf] |= uint64{1} << edge.To;
                if (edge.Rule.DurationSeconds > 0)
                {
                    RecordPeak(code.States[leaf].Players | code.States[edge.To].Players, outCapacity);
                }
                if (edge.Rule.ExitSeconds == 0 && edge.Rule.DurationSeconds == 0)
                {
                    immediate[leaf] |= uint64{1} << edge.To;
                }
            }
        }
    }
    for (usize via = 0; via < count; ++via)
    {
        for (usize from = 0; from < count; ++from)
        {
            if ((reachable[from] & (uint64{1} << via)) != 0)
            {
                reachable[from] |= reachable[via];
            }
            if ((immediate[from] & (uint64{1} << via)) != 0)
            {
                immediate[from] |= immediate[via];
            }
        }
    }
    const uint64 leaves = reachable[initial] | (uint64{1} << initial);
    uint64 active = 0;
    for (usize index = 0; index < count; ++index)
    {
        if ((immediate[index] & (uint64{1} << index)) != 0)
        {
            for (const Edge& edge : code.Edges)
            {
                if (edge.To == index && edge.Rule.ExitSeconds == 0 && edge.Rule.DurationSeconds == 0)
                {
                    outDiagnostic = {PoseField::Transition, edge.Rule.Id};
                    return false;
                }
            }
        }
        if ((leaves & (uint64{1} << index)) != 0)
        {
            active |= code.States[index].Path;
        }
    }
    for (usize index = 0; index < count; ++index)
    {
        if ((active & (uint64{1} << index)) == 0)
        {
            outDiagnostic = {PoseField::State, code.States[index].Id};
            return false;
        }
    }
    return true;
}

bool CompileEdges(const PoseProgram& source, PosePlanStorage& inoutStorage, PoseDiagnostic& outDiagnostic) noexcept
{
    Program& code = inoutStorage.Code;
    Frame& live = inoutStorage.GetLive();
    live.Leaf = FindState(code, source.InitialId);
    if (live.Leaf == NO_STATE || code.States[live.Leaf].Players == 0)
    {
        outDiagnostic = {PoseField::State, source.InitialId};
        return false;
    }
    for (usize index = live.Leaf; index != NO_STATE; index = code.States[index].Parent)
    {
        live.Path[code.States[index].Depth] = code.States[index].Id;
    }
    for (usize index = 0; index < source.Transitions.GetSize(); ++index)
    {
        const PoseTransition& rule = source.Transitions[index];
        outDiagnostic = {PoseField::Transition, rule.Id};
        Edge& edge = code.Edges[index];
        edge = {rule, FindState(code, rule.FromId), FindState(code, rule.ToId)};
        if (rule.Id == 0 || rule.InputIndex >= source.InputCount || edge.From == NO_STATE || edge.To == NO_STATE ||
            code.States[edge.To].Players == 0 || code.States[edge.To].Contains(edge.From) == true)
        {
            return false;
        }
        for (usize prior = 0; prior < index; ++prior)
        {
            if (code.Edges[prior].Rule.Id == rule.Id)
            {
                return false;
            }
        }
        if (IsTime(rule.ExitSeconds) == false || IsTime(rule.DurationSeconds) == false)
        {
            outDiagnostic.Field =
                IsTime(rule.ExitSeconds) == false ? PoseField::ExitSeconds : PoseField::DurationSeconds;
            return false;
        }
    }
    return ValidateGraph(code, live.Leaf, code.Capacity, outDiagnostic);
}
} // namespace

PosePlan::PosePlan() noexcept = default;
PosePlan::~PosePlan() noexcept = default;
PosePlan::PosePlan(PosePlan&& other) noexcept = default;
PosePlan& PosePlan::operator=(PosePlan&& other) noexcept = default;

AnimationStatus PosePlan::TryCompile(const Skeleton& skeleton,
                                     foundation::BorrowedView<const Clip> clips,
                                     const PoseProgram& program,
                                     PoseDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {PoseField::Limits, 0};
    if (skeleton.IsPrepared() == false || clips.IsValid() == false || program.Players.IsValid() == false ||
        program.States.IsValid() == false || program.Transitions.IsValid() == false ||
        program.States.IsEmpty() == true || clips.IsEmpty() == true || clips.GetSize() != program.Players.GetSize())
    {
        return AnimationStatus::InvalidArgument;
    }
    if (clips.GetSize() > MAX_PLAN_PLAYERS || program.States.GetSize() > MAX_PLAN_STATES ||
        program.Transitions.GetSize() > MAX_PLAN_TRANSITIONS || program.EventCapacity > MAX_PLAN_EVENTS ||
        skeleton.GetJointCount() > DEFAULT_SKELETON_MAX_JOINTS)
    {
        return AnimationStatus::BudgetExceeded;
    }
    foundation::usize operations = 0;
    foundation::usize buffers = PLAN_FIXED_POSES + clips.GetSize();
    for (const PoseState& state : program.States)
    {
        if (state.Layers.IsValid() == false)
        {
            outDiagnostic = {PoseField::State, state.Id};
            return AnimationStatus::InvalidArgument;
        }
        if (state.Layers.GetSize() > MAX_PLAN_LAYERS - operations)
        {
            return AnimationStatus::BudgetExceeded;
        }
        operations += state.Layers.GetSize();
        for (const PoseLayer& layer : state.Layers)
        {
            buffers += layer.ReferencePlayerId == 0 ? 0 : 1;
        }
    }
    if (buffers > program.MaxPoseBuffers)
    {
        return AnimationStatus::BudgetExceeded;
    }
    detail::PosePlanStorage* storageOrNull = new (std::nothrow) detail::PosePlanStorage;
    foundation::UniquePtr<detail::PosePlanStorage> candidate(storageOrNull);
    if (candidate.Get() == nullptr)
    {
        return AnimationStatus::OutOfMemory;
    }
    constexpr foundation::usize EVENT_BUFFERS = 3;
    candidate->Code.Capacity.PoseBuffers = buffers;
    candidate->Code.Capacity.ScratchBytes =
        buffers * skeleton.GetJointCount() * sizeof(foundation::math::TransformTRS) +
        EVENT_BUFFERS * program.EventCapacity * sizeof(ClipEvent);
    AnimationStatus status = Reserve(skeleton, program, operations, *candidate);
    if (status == AnimationStatus::Success)
    {
        status = BindPlayers(skeleton, clips, program, candidate->Code, outDiagnostic);
    }
    if (status == AnimationStatus::Success)
    {
        status = CompileStates(skeleton, clips, program, candidate->Code, outDiagnostic);
    }
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    if (CompileEdges(program, *candidate, outDiagnostic) == false)
    {
        return AnimationStatus::InvalidHierarchy;
    }
    detail::Frame& live = candidate->GetLive();
    for (foundation::usize index = 0; index < clips.GetSize(); ++index)
    {
        if ((candidate->Code.States[live.Leaf].Players & (foundation::uint64{1} << index)) != 0)
        {
            const PosePlayer& settings = program.Players[index];
            status = TryActivateClipPlayer(clips[index],
                                           {settings.Id, 1, settings.StartSeconds, settings.Rate},
                                           live.Players[index]);
            if (status != AnimationStatus::Success)
            {
                outDiagnostic = {PoseField::Player, settings.Id};
                return status;
            }
        }
    }
    mStorage = foundation::Move(candidate);
    outDiagnostic = {};
    return AnimationStatus::Success;
}
} // namespace ludus::animation
