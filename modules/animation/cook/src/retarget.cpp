#include <ludus/animation/cook/retarget.hpp>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <ludus/animation/pose.hpp>

namespace ludus::animation::cook
{
namespace
{
using namespace foundation;
using namespace foundation::math;
constexpr usize CHAIN_SIZE = 3;
// Bound the dense staging copy as well as the separate track and time dimensions.
constexpr usize MAX_LOCAL_SAMPLES = usize{1} << 20U;
constexpr float32 CONTACT_LIMIT_METERS = 0.001F;
constexpr Vector3 UNIT_SCALE{1, 1, 1};

struct Bake final
{
    Array<uint32> SourceIndices;
    Array<uint64> TargetIds;
    Array<TransformTRS> Samples;
    Array<RootTransform> Roots;
    LocalPose Source;
    LocalPose Target;
    ComponentPose Component;
    ModifierPipeline Solver;
    uint32 Ankle = 0;
};

AnimationStatus Bind(const Skeleton& sourceRig,
                     const Skeleton& targetRig,
                     const StepProfile& profile,
                     Bake& inoutBake,
                     StepDiagnostic& outDiagnostic) noexcept
{
    const uint32 count = targetRig.GetJointCount();
    if (sourceRig.GetJointCount() != count || profile.SourceRig != sourceRig.GetCompatibility() ||
        profile.TargetRig != targetRig.GetCompatibility() || sourceRig.GetMetersPerUnit() != 1 ||
        targetRig.GetMetersPerUnit() != 1)
    {
        return AnimationStatus::IncompatibleSkeleton;
    }
    if (profile.SourceIds.GetSize() != count || profile.SourceIds.GetDataOrNull() == nullptr)
    {
        return AnimationStatus::InvalidArgument;
    }
    Array<bool> mapped;
    if (mapped.TryResize(count, false) == false || inoutBake.SourceIndices.TryResize(count) == false ||
        inoutBake.TargetIds.TryResize(count) == false)
    {
        return AnimationStatus::OutOfMemory;
    }
    for (uint32 joint = 0; joint < count; ++joint)
    {
        const SkeletonJointRecord& target = targetRig.GetJoints()[joint];
        const uint64 id = profile.SourceIds[joint];
        outDiagnostic = { .SourceId = id, .TargetId = target.JointId };
        uint32& index = inoutBake.SourceIndices[joint];
        if (sourceRig.TryFindJointIndex(id, index) != AnimationStatus::Success || mapped[index] == true)
        {
            return AnimationStatus::InvalidJointId;
        }
        mapped[index] = true;
        inoutBake.TargetIds[joint] = target.JointId;
        const SkeletonJointRecord& source = sourceRig.GetJoints()[index];
        const uint32 parent = joint == 0 ? NO_PARENT_JOINT : inoutBake.SourceIndices[target.ParentIndex];
        if (source.ParentIndex != parent)
        {
            return AnimationStatus::InvalidHierarchy;
        }
        if (source.RestLocal.Scale != UNIT_SCALE || target.RestLocal.Scale != UNIT_SCALE)
        {
            return AnimationStatus::UnsupportedScale;
        }
    }
    outDiagnostic = { .TargetId = profile.Plant.AnkleId };
    if (targetRig.TryFindJointIndex(profile.Plant.AnkleId, inoutBake.Ankle) != AnimationStatus::Success)
    {
        return AnimationStatus::InvalidJointId;
    }
    const uint32 knee = targetRig.GetJoints()[inoutBake.Ankle].ParentIndex;
    if (knee == NO_PARENT_JOINT || targetRig.GetJoints()[knee].ParentIndex == NO_PARENT_JOINT)
    {
        return AnimationStatus::InvalidHierarchy;
    }
    const uint32 hip = targetRig.GetJoints()[knee].ParentIndex;
    const StaticArray<ModifierSlot, CHAIN_SIZE> slots{{{hip, true}, {knee, true}, {inoutBake.Ankle, true}}};
    const PoseModifier solve
    {
        .Id = profile.Plant.AnkleId,
        .Kind = ModifierKind::TwoBone,
        .Joints = slots,
        .Settings = { .ShouldOrientTip = true },
    };
    return inoutBake.Solver.TryPrepare(targetRig, {&solve, 1});
}

AnimationStatus Transfer(const Skeleton& sourceRig,
                         const Skeleton& targetRig,
                         float32 scale,
                         Bake& inoutBake,
                         StepDiagnostic& inoutDiagnostic) noexcept
{
    for (uint32 joint = 0; joint < targetRig.GetJointCount(); ++joint)
    {
        const uint32 index = inoutBake.SourceIndices[joint];
        const SkeletonJointRecord& source = sourceRig.GetJoints()[index];
        const TransformTRS& sample = inoutBake.Source.GetJoints()[index];
        TransformTRS target = targetRig.GetJoints()[joint].RestLocal;
        inoutDiagnostic.SourceId = source.JointId;
        inoutDiagnostic.TargetId = inoutBake.TargetIds[joint];
        if (sample.Scale != UNIT_SCALE)
        {
            return AnimationStatus::UnsupportedScale;
        }
        if (joint == 0)
        {
            target.Translation = target.Translation + (sample.Translation - source.RestLocal.Translation) * scale;
        }
        else if (sample.Translation != source.RestLocal.Translation)
        {
            return AnimationStatus::InvalidTransform;
        }
        target.Rotation = target.Rotation * (Conjugate(source.RestLocal.Rotation) * sample.Rotation);
        const AnimationStatus status = inoutBake.Target.TrySetJoint(joint, target);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
    }
    return AnimationStatus::Success;
}

// Thanks to Michael Gleicher, Retargetting Motion to New Characters, SIGGRAPH '98, §3.5
// (https://ai.stanford.edu/~latombe/cs99k/2000/gleicher.pdf). Choose the new foothold once
// in the target frame. Use the existing analytic leg solve rather than a spacetime optimizer.
AnimationStatus BakeKeys(const Skeleton& sourceRig,
                         const Clip& source,
                         const Skeleton& targetRig,
                         const StepProfile& profile,
                         Bake& inoutBake,
                         StepDiagnostic& outDiagnostic) noexcept
{
    const FootPlant& plant = profile.Plant;
    const float64 rate = source.GetSampleRateHertz();
    const ModifierInput input
    {
        .TargetWorld = { .Translation = plant.AnchorWorld - plant.SoleLocal },
        .PoleWorld = plant.PoleWorld,
    };
    for (uint32 key = 0; key < source.GetSampleCount(); ++key)
    {
        outDiagnostic = { .Key = key };
        const float64 time = key == source.GetSampleCount() - 1 ? source.GetDurationSeconds() : key / rate;
        RootTransform& root = inoutBake.Roots[key];
        if (TrySampleClip(source, time, inoutBake.Source) != AnimationStatus::Success ||
            TrySampleClipRoot(source, time, root) != AnimationStatus::Success)
        {
            return AnimationStatus::InvalidArgument;
        }
        root.Translation = root.Translation * profile.TravelScale;
        AnimationStatus status = Transfer(sourceRig, targetRig, profile.TravelScale, inoutBake, outDiagnostic);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
        const LocalPose* poseOrNull = &inoutBake.Target;
        if (profile.ShouldPlant == true && key >= plant.FirstKey && key <= plant.LastKey)
        {
            outDiagnostic = { .TargetId = plant.AnkleId, .Key = key };
            const ModifierTick tick
            {
                .Tick = key + 1,
                .Seconds = static_cast<float32>(1 / rate),
                .ComponentToWorld = root,
            };
            status = inoutBake.Solver.TryStage(targetRig, inoutBake.Target, tick, {&input, 1});
            if (status != AnimationStatus::Success)
            {
                return status;
            }
            if (inoutBake.Solver.Commit() == false)
            {
                return AnimationStatus::NotEvaluated;
            }
            const SolveResult result = inoutBake.Solver.GetReports()[0].Result;
            if (result != SolveResult::Reached)
            {
                outDiagnostic.Solve = result;
                return AnimationStatus::OutOfRange;
            }
            poseOrNull = inoutBake.Solver.GetPoseOrNull();
        }
        if (poseOrNull == nullptr)
        {
            return AnimationStatus::NotEvaluated;
        }
        for (const TransformTRS& local : poseOrNull->GetJoints())
        {
            if (inoutBake.Samples.TryAdd(local) == false)
            {
                return AnimationStatus::OutOfMemory;
            }
        }
    }
    return AnimationStatus::Success;
}

AnimationStatus
Measure(const Skeleton& rig, Bake& inoutBake, RetargetedStep& inoutStep, StepDiagnostic& outDiagnostic) noexcept
{
    const Clip& motion = inoutStep.Motion;
    FootPlant& contact = inoutStep.Contact;
    const Vector3 requested = contact.AnchorWorld;
    for (uint32 half = contact.FirstKey * 2; half <= contact.LastKey * 2; ++half)
    {
        outDiagnostic = { .TargetId = contact.AnkleId, .Key = half / 2 };
        const float64 time = half == (motion.GetSampleCount() - 1) * 2 ? motion.GetDurationSeconds()
                                                                       : half / (2 * motion.GetSampleRateHertz());
        RootTransform root;
        if (TrySampleClip(motion, time, inoutBake.Target) != AnimationStatus::Success ||
            TrySampleClipRoot(motion, time, root) != AnimationStatus::Success ||
            TryEvaluateComponentPose(rig, inoutBake.Target, inoutBake.Component) != AnimationStatus::Success)
        {
            return AnimationStatus::InvalidTransform;
        }
        const Vector3 sole = TransformPoint(inoutBake.Component.GetJoints()[inoutBake.Ankle], contact.SoleLocal);
        const Vector3 point = root.Translation + Rotate(root.Rotation, sole);
        if (IsFinite(point) == false ||
            (inoutStep.WasCorrected == true && Distance(point, requested) > CONTACT_LIMIT_METERS))
        {
            return AnimationStatus::OutOfRange;
        }
        if (half == contact.FirstKey * 2)
        {
            contact.AnchorWorld = point;
        }
        const Vector3 delta = point - contact.AnchorWorld;
        inoutStep.PeakHeight = Max(inoutStep.PeakHeight, Abs(point.Y - requested.Y));
        inoutStep.PeakSlip = Max(inoutStep.PeakSlip, Length(Vector2{delta.X, delta.Z}));
    }
    return AnimationStatus::Success;
}
} // namespace

AnimationStatus TryRetargetStep(const Skeleton& sourceRig,
                                const Clip& source,
                                const Skeleton& targetRig,
                                const StepProfile& profile,
                                ClipIdentity identity,
                                RetargetedStep& outStep,
                                StepDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    const uint32 count = source.GetSampleCount();
    const float64 rate = source.GetSampleRateHertz();
    const FootPlant& plant = profile.Plant;
    if (source.IsPrepared() == false || source.GetWrapMode() != ClipWrapMode::Clamp ||
        source.GetRootMode() != RootMotionMode::Planar || count < 2 ||
        Abs((count - 1) / rate - source.GetDurationSeconds()) > CLIP_SAMPLE_TIME_TOLERANCE_SECONDS ||
        profile.Identity.AuthoringId == 0 || identity.AuthoringId == 0 || IsFinite(profile.TravelScale) == false ||
        profile.TravelScale <= 0)
    {
        return AnimationStatus::InvalidArgument;
    }
    if (source.GetSkeletonCompatibility() != sourceRig.GetCompatibility())
    {
        return AnimationStatus::IncompatibleSkeleton;
    }
    if (count > DEFAULT_CLIP_MAX_SAMPLES || targetRig.GetJointCount() > DEFAULT_CLIP_MAX_TRACKS ||
        targetRig.GetJointCount() > MAX_LOCAL_SAMPLES / count)
    {
        return AnimationStatus::BudgetExceeded;
    }
    if (plant.FirstKey >= plant.LastKey || plant.LastKey >= count || IsFinite(plant.AnchorWorld) == false ||
        IsFinite(plant.SoleLocal) == false || IsFinite(plant.PoleWorld) == false ||
        Abs(Dot(plant.PoleWorld, plant.PoleWorld) - 1) > JOINT_ROTATION_UNIT_TOLERANCE)
    {
        outDiagnostic.TargetId = plant.AnkleId;
        return AnimationStatus::InvalidArgument;
    }
    Bake bake;
    AnimationStatus status = Bind(sourceRig, targetRig, profile, bake, outDiagnostic);
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    outDiagnostic = {};
    if (bake.Roots.TryResize(count) == false ||
        bake.Samples.TryEnsureCapacity(static_cast<usize>(count) * targetRig.GetJointCount()) == false ||
        TryPrepareLocalPose(sourceRig, bake.Source) != AnimationStatus::Success ||
        TryPrepareLocalPose(targetRig, bake.Target) != AnimationStatus::Success ||
        TryPrepareComponentPose(targetRig, bake.Component) != AnimationStatus::Success)
    {
        return AnimationStatus::OutOfMemory;
    }
    status = BakeKeys(sourceRig, source, targetRig, profile, bake, outDiagnostic);
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    RootTransform origin = source.GetRootReferenceOffset();
    origin.Translation = origin.Translation * profile.TravelScale;
    const ClipPackage package
    {
        .Identity = identity,
        .DurationSeconds = source.GetDurationSeconds(),
        .SampleRateHertz = rate,
        .SampleCount = count,
        .TrackJointIds = bake.TargetIds,
        .Samples = bake.Samples,
        .Events = source.GetEvents(),
        .RootMode = RootMotionMode::Planar,
        .RootSamples = bake.Roots,
        .RootEnd = bake.Roots[count - 1],
        .RootReferenceOffset = origin,
    };
    RetargetedStep candidate
    {
        .Motion = {},
        .Source = source.GetIdentity(),
        .SourceFingerprint = source.GetFingerprint(),
        .Profile = profile.Identity,
        .Contact = plant,
        .WasCorrected = profile.ShouldPlant,
    };
    outDiagnostic = {};
    status = TryPrepareClip(package, targetRig, {}, candidate.Motion);
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    status = Measure(targetRig, bake, candidate, outDiagnostic);
    if (status == AnimationStatus::Success)
    {
        outStep = Move(candidate);
        outDiagnostic = {};
    }
    return status;
}
} // namespace ludus::animation::cook
