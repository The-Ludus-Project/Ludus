#include <ludus/animation/modifiers.hpp>

#include "internal/constraints.hpp"
#include "internal/storage.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <new>

namespace ludus::animation
{
namespace detail
{
using Slots = StaticArray<ModifierSlot, MAX_MODIFIER_SLOTS>;
using GameBytes = StaticArray<uint8, MAX_MODIFIER_BYTES>;

struct Operation final
{
    PoseModifier Descriptor{};
    Slots Joints{};
    Slots Curves{};
};

struct ModifierFrame final
{
    LocalPose Pose;
    StaticArray<float32, MAX_POSE_CURVES> Curves{};
    StaticArray<ModifierReport, MAX_MODIFIERS> Reports{};
    StaticArray<ConstraintHistory, MAX_MODIFIERS> History{};
    StaticArray<GameBytes, MAX_MODIFIERS> GameState{};
    uint64 Tick = 0;
};

struct ModifierStorage final
{
    StaticArray<Operation, MAX_MODIFIERS> Operations{};
    StaticArray<ModifierFrame, 2> Frames{};
    ComponentPose Component;
    SkeletonIdentity Identity{};
    usize Count = 0;
    usize CurveCount = 0;
    usize Live = 0;
    uint64 Revision = 0;
    bool HasCommitted = false;
    bool HasCandidate = false;
};
} // namespace detail

namespace
{
using namespace detail;

bool CopySlots(BorrowedView<const ModifierSlot> slots, usize limit, bool isExtract, Slots& outSlots) noexcept
{
    if (slots.IsValid() == false || slots.GetSize() > MAX_MODIFIER_SLOTS)
    {
        return false;
    }
    for (usize index = 0; index < slots.GetSize(); ++index)
    {
        const ModifierSlot slot = slots[index];
        if (slot.Index >= limit || (slot.CanWrite == true && isExtract == true))
        {
            return false;
        }
        for (usize prior = 0; prior < index; ++prior)
        {
            if (slots[prior].Index == slot.Index)
            {
                return false;
            }
        }
        outSlots[index] = slot;
    }
    return true;
}

bool HasOverlap(BorrowedView<const ModifierSlot> slotsA, BorrowedView<const ModifierSlot> slotsB) noexcept
{
    for (const ModifierSlot a : slotsA)
    {
        for (const ModifierSlot b : slotsB)
        {
            if (a.CanWrite == true && b.CanWrite == true && a.Index == b.Index)
            {
                return true;
            }
        }
    }
    return false;
}

bool IsValidOperation(const Skeleton& skeleton, const PoseModifier& operation) noexcept
{
    if (operation.Kind == ModifierKind::Game)
    {
        return operation.FunctionOrNull != nullptr && operation.Overlap != SharedWrite::Yield;
    }
    constexpr usize LIMB_JOINTS = 3;
    const usize count = operation.Kind == ModifierKind::Aim ? 1 : LIMB_JOINTS;
    if (operation.Kind > ModifierKind::Contact || operation.Stage != ModifierStage::Constraints ||
        operation.Joints.GetSize() != count || operation.Curves.IsEmpty() == false ||
        operation.FunctionOrNull != nullptr || AreValidSettings(operation.Settings) == false ||
        (operation.Kind == ModifierKind::Contact && operation.Overlap == SharedWrite::Yield))
    {
        return false;
    }
    for (usize index = 0; index < count; ++index)
    {
        const ModifierSlot slot = operation.Joints[index];
        if (slot.CanWrite == false ||
            (index > 0 && skeleton.GetJoints()[slot.Index].ParentIndex != operation.Joints[index - 1].Index))
        {
            return false;
        }
    }
    return true;
}

bool BindOperation(const Skeleton& skeleton, const PoseModifier& source, ModifierStorage& inoutStorage) noexcept
{
    Operation& operation = inoutStorage.Operations[inoutStorage.Count];
    const bool isExtract = source.Stage == ModifierStage::Extract;
    if (source.Id == 0 || source.Stage > ModifierStage::Extract || source.Overlap > SharedWrite::Yield ||
        CopySlots(source.Joints, skeleton.GetJointCount(), isExtract, operation.Joints) == false ||
        CopySlots(source.Curves, inoutStorage.CurveCount, isExtract, operation.Curves) == false ||
        IsValidOperation(skeleton, source) == false)
    {
        return false;
    }
    bool hasOverlap = false;
    for (usize index = 0; index < inoutStorage.Count; ++index)
    {
        const PoseModifier& prior = inoutStorage.Operations[index].Descriptor;
        if (source.Id == prior.Id || source.Stage < prior.Stage)
        {
            return false;
        }
        if (prior.Overlap != SharedWrite::Yield &&
            (HasOverlap(source.Joints, prior.Joints) == true || HasOverlap(source.Curves, prior.Curves) == true))
        {
            hasOverlap = true;
        }
    }
    if ((hasOverlap == true && source.Overlap == SharedWrite::Reject) ||
        (hasOverlap == false && source.Overlap == SharedWrite::Yield))
    {
        return false;
    }
    operation.Descriptor = source;
    operation.Descriptor.Joints = {operation.Joints.GetData(), source.Joints.GetSize()};
    operation.Descriptor.Curves = {operation.Curves.GetData(), source.Curves.GetSize()};
    ++inoutStorage.Count;
    return true;
}

AnimationStatus RunGame(const PoseModifier& operation,
                        const ModifierTick& tick,
                        const ModifierInput& input,
                        const ComponentPose& component,
                        GameBytes& inoutState,
                        ModifierFrame& inoutFrame) noexcept
{
    StaticArray<ModifierJoint, MAX_MODIFIER_SLOTS> joints{};
    StaticArray<float32, MAX_MODIFIER_SLOTS> curves{};
    GameBytes scratch{};
    for (usize index = 0; index < operation.Joints.GetSize(); ++index)
    {
        const uint32 joint = operation.Joints[index].Index;
        joints[index].Local = inoutFrame.Pose.GetJoints()[joint];
        if (operation.ShouldReadComponent == true)
        {
            joints[index].Component = component.GetJoints()[joint];
        }
    }
    for (usize index = 0; index < operation.Curves.GetSize(); ++index)
    {
        curves[index] = inoutFrame.Curves[operation.Curves[index].Index];
    }
    const AnimationStatus status = operation.FunctionOrNull(
    {
        .Tick = tick,
        .Input = input,
        .Joints = {joints.GetData(), operation.Joints.GetSize()},
        .Curves = {curves.GetData(), operation.Curves.GetSize()},
        .State = {inoutState.GetData(), operation.StateBytes},
        .Scratch = {scratch.GetData(), operation.ScratchBytes},
    });
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    for (usize index = 0; index < operation.Joints.GetSize(); ++index)
    {
        const ModifierSlot slot = operation.Joints[index];
        const math::TransformTRS& local = joints[index].Local;
        const math::TransformTRS& original = inoutFrame.Pose.GetJoints()[slot.Index];
        if (slot.CanWrite == true)
        {
            const AnimationStatus edit = inoutFrame.Pose.TrySetJoint(slot.Index, local);
            if (edit != AnimationStatus::Success)
            {
                return edit;
            }
        }
        else if (local.Translation != original.Translation || local.Rotation != original.Rotation ||
                 local.Scale != original.Scale)
        {
            return AnimationStatus::InvalidArgument;
        }
    }
    for (usize index = 0; index < operation.Curves.GetSize(); ++index)
    {
        const ModifierSlot slot = operation.Curves[index];
        if (math::IsFinite(curves[index]) == false ||
            (slot.CanWrite == false && curves[index] != inoutFrame.Curves[slot.Index]))
        {
            return AnimationStatus::InvalidArgument;
        }
        inoutFrame.Curves[slot.Index] = curves[index];
    }
    return AnimationStatus::Success;
}
} // namespace

ModifierPipeline::ModifierPipeline() noexcept = default;
ModifierPipeline::~ModifierPipeline() noexcept = default;
ModifierPipeline::ModifierPipeline(ModifierPipeline&& other) noexcept = default;
ModifierPipeline& ModifierPipeline::operator=(ModifierPipeline&& other) noexcept = default;

AnimationStatus ModifierPipeline::TryPrepare(const Skeleton& skeleton,
                                             foundation::BorrowedView<const PoseModifier> program,
                                             foundation::usize curveCount) noexcept
{
    if (skeleton.IsPrepared() == false || program.IsValid() == false)
    {
        return AnimationStatus::InvalidArgument;
    }
    if (program.GetSize() > MAX_MODIFIERS || curveCount > MAX_POSE_CURVES)
    {
        return AnimationStatus::BudgetExceeded;
    }
    detail::ModifierStorage* storageOrNull = new (std::nothrow) detail::ModifierStorage;
    foundation::UniquePtr<detail::ModifierStorage> candidate(storageOrNull);
    if (candidate.Get() == nullptr)
    {
        return AnimationStatus::OutOfMemory;
    }
    candidate->Identity = skeleton.GetIdentity();
    candidate->CurveCount = curveCount;
    for (const PoseModifier& operation : program)
    {
        if (operation.StateBytes > MAX_MODIFIER_BYTES || operation.ScratchBytes > MAX_MODIFIER_BYTES ||
            operation.Joints.GetSize() > MAX_MODIFIER_SLOTS || operation.Curves.GetSize() > MAX_MODIFIER_SLOTS)
        {
            return AnimationStatus::BudgetExceeded;
        }
        if (BindOperation(skeleton, operation, *candidate) == false)
        {
            return AnimationStatus::InvalidArgument;
        }
    }
    for (detail::ModifierFrame& frame : candidate->Frames)
    {
        const AnimationStatus status = TryPrepareLocalPose(skeleton, frame.Pose);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
    }
    const AnimationStatus status = TryPrepareComponentPose(skeleton, candidate->Component);
    if (status == AnimationStatus::Success)
    {
        mStorage = foundation::Move(candidate);
    }
    return status;
}

AnimationStatus ModifierPipeline::TryStage(const Skeleton& skeleton,
                                           const LocalPose& authored,
                                           const ModifierTick& tick,
                                           foundation::BorrowedView<const ModifierInput> inputs,
                                           foundation::BorrowedView<const foundation::float32> curves) noexcept
{
    using namespace detail;
    if (mStorage.Get() == nullptr)
    {
        return AnimationStatus::InvalidArgument;
    }
    ModifierStorage& storage = *mStorage;
    storage.HasCandidate = false;
    const ModifierFrame& live = storage.Frames[storage.Live];
    ModifierFrame& next = storage.Frames[1 - storage.Live];
    if (inputs.IsValid() == false || inputs.GetSize() != storage.Count || curves.IsValid() == false ||
        curves.GetSize() != storage.CurveCount || IsRigidFrame(tick.ComponentToWorld) == false ||
        math::IsFinite(tick.Seconds) == false || tick.Seconds <= 0 ||
        (storage.HasCommitted == true && tick.ShouldReset == false && tick.Tick <= live.Tick))
    {
        return AnimationStatus::InvalidArgument;
    }
    if (skeleton.GetIdentity() != storage.Identity || skeleton.GetCompatibility() != next.Pose.GetCompatibility() ||
        authored.GetCompatibility() != next.Pose.GetCompatibility() ||
        authored.GetJointCount() != next.Pose.GetJointCount())
    {
        return AnimationStatus::IncompatibleSkeleton;
    }
    next.Tick = tick.Tick;
    for (uint32 index = 0; index < authored.GetJointCount(); ++index)
    {
        const AnimationStatus status = next.Pose.TrySetJoint(index, authored.GetJoints()[index]);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
    }
    for (usize index = 0; index < curves.GetSize(); ++index)
    {
        if (math::IsFinite(curves[index]) == false)
        {
            return AnimationStatus::InvalidArgument;
        }
        next.Curves[index] = curves[index];
    }
    bool hasComponent = false;
    for (usize index = 0; index < storage.Count; ++index)
    {
        const PoseModifier& operation = storage.Operations[index].Descriptor;
        const ModifierInput input = inputs[index];
        if (input.Schema != operation.Schema || math::IsFinite(input.Weight) == false || input.Weight < 0 ||
            input.Weight > 1)
        {
            return AnimationStatus::InvalidArgument;
        }
        next.Reports[index] = { .Id = operation.Id };
        next.History[index] = tick.ShouldReset == true ? ConstraintHistory{} : live.History[index];
        next.GameState[index] = tick.ShouldReset == true ? GameBytes{} : live.GameState[index];
        if (hasComponent == false && (operation.Kind != ModifierKind::Game || operation.ShouldReadComponent == true))
        {
            const AnimationStatus status = TryEvaluateComponentPose(skeleton, next.Pose, storage.Component);
            if (status != AnimationStatus::Success)
            {
                return status;
            }
            hasComponent = true;
        }
        const uint64 before = next.Pose.GetRevision();
        const AnimationStatus result =
            operation.Kind == ModifierKind::Game
                ? RunGame(operation, tick, input, storage.Component, next.GameState[index], next)
                : SolveConstraint(skeleton,
                                  operation,
                                  tick,
                                  input,
                                  storage.Component,
                                  next.Pose,
                                  next.History[index],
                                  next.Reports[index]);
        if (result != AnimationStatus::Success)
        {
            return result;
        }
        const ModifierReport& report = next.Reports[index];
        if (math::IsFinite(report.PositionError) == false || math::IsFinite(report.AngleError) == false ||
            math::IsFinite(report.RollError) == false || math::IsFinite(report.Swivel) == false ||
            math::IsFinite(report.AnchorWorld) == false)
        {
            return AnimationStatus::OutOfRange;
        }
        if (next.Pose.GetRevision() != before)
        {
            hasComponent = false;
        }
    }
    const AnimationStatus status = hasComponent == true
                                       ? AnimationStatus::Success
                                       : TryEvaluateComponentPose(skeleton, next.Pose, storage.Component);
    storage.HasCandidate = status == AnimationStatus::Success;
    if (storage.HasCandidate == true)
    {
        // Recycled buffers must never share a revision with a previous FK snapshot.
        next.Pose.mStorage->Revision = ++storage.Revision;
    }
    return status;
}

foundation::BorrowedView<const foundation::math::Affine3> ModifierPipeline::GetCandidateJoints() const noexcept
{
    if (mStorage.Get() == nullptr || mStorage->HasCandidate == false)
    {
        return {};
    }
    return mStorage->Component.GetJoints();
}

foundation::BorrowedView<const foundation::float32> ModifierPipeline::GetCandidateCurves() const noexcept
{
    if (mStorage.Get() == nullptr || mStorage->HasCandidate == false)
    {
        return {};
    }
    return {mStorage->Frames[1 - mStorage->Live].Curves.GetData(), mStorage->CurveCount};
}

bool ModifierPipeline::Commit() noexcept
{
    if (mStorage.Get() == nullptr || mStorage->HasCandidate == false)
    {
        return false;
    }
    mStorage->HasCandidate = false;
    mStorage->HasCommitted = true;
    mStorage->Live = 1 - mStorage->Live;
    return true;
}

const LocalPose* ModifierPipeline::GetPoseOrNull() const noexcept
{
    return mStorage.Get() != nullptr && mStorage->HasCommitted == true ? &mStorage->Frames[mStorage->Live].Pose
                                                                       : nullptr;
}

foundation::BorrowedView<const ModifierReport> ModifierPipeline::GetReports() const noexcept
{
    if (GetPoseOrNull() == nullptr)
    {
        return {};
    }
    return {mStorage->Frames[mStorage->Live].Reports.GetData(), mStorage->Count};
}

foundation::BorrowedView<const foundation::float32> ModifierPipeline::GetCurves() const noexcept
{
    if (GetPoseOrNull() == nullptr)
    {
        return {};
    }
    return {mStorage->Frames[mStorage->Live].Curves.GetData(), mStorage->CurveCount};
}
} // namespace ludus::animation
