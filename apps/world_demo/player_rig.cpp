#include "internal/player_rig.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/transform.hpp>

namespace ludus::world_demo
{
namespace
{
using animation::AnimationStatus;
constexpr foundation::uint64 HAND_ID = 1;
constexpr foundation::uint64 TIP_ID = 2;
constexpr foundation::uint32 TIP_INDEX = 1;
constexpr foundation::uint32 JOINT_COUNT = 2;
constexpr foundation::uint32 SAMPLE_COUNT = 2;
constexpr foundation::float32 EXTENDED_HAND_METRES = 1.25F;
} // namespace

AnimationStatus PlayerRig::Prepare(PlayerPose& outPose) noexcept
{
    // The weapon is rigid. Only the hand is keyed, so the tip follows it through forward kinematics.
    const foundation::StaticArray<animation::SkeletonJointRecord, JOINT_COUNT> joints{{
        { .JointId = HAND_ID, .SubtreeEnd = JOINT_COUNT, .RestLocal = { .Translation = {1, 0, 0} } },
        { .JointId = TIP_ID, .ParentIndex = 0, .SubtreeEnd = JOINT_COUNT, .RestLocal = { .Translation = {1, 0, 0} } },
    }};
    AnimationStatus status = animation::TryPrepareSkeleton(
        {
            .Identity =
            {
                .AuthoringId = 1,
                .Revision = 1,
            },
            .Joints = joints,
        },
        {},
        mSkeleton);
    if (status != AnimationStatus::Success)
    {
        return status;
    }

    const foundation::StaticArray<foundation::math::TransformTRS, SAMPLE_COUNT> samples{{
        joints[0].RestLocal,
        { .Translation = {EXTENDED_HAND_METRES, 0, 0} },
    }};
    const animation::ClipPackage package
    {
        .Identity = { .AuthoringId = 1, .Revision = 1 },
        .DurationSeconds = 1,
        .SampleRateHertz = SAMPLE_COUNT,
        .SampleCount = SAMPLE_COUNT,
        .WrapMode = animation::ClipWrapMode::Loop,
        .TrackJointIds = {&HAND_ID, 1},
        .Samples = samples,
    };
    status = animation::TryPrepareClip(package, mSkeleton, {}, mClip);
    if (status == AnimationStatus::Success)
    {
        const animation::PosePlayer player{ .Id = HAND_ID };
        const animation::PoseLayer layer{ .Id = HAND_ID, .PlayerId = player.Id };
        const animation::PoseState state{ .Id = HAND_ID, .Layers = {&layer, 1} };
        animation::PoseDiagnostic diagnostic;
        status = mPlan.TryCompile(
            mSkeleton,
            {&mClip, 1},
            { .Players = {&player, 1}, .States = {&state, 1}, .InitialId = state.Id, .EventCapacity = 0 },
            diagnostic);
    }
    if (status == AnimationStatus::Success)
    {
        status = animation::TryPrepareComponentPose(mSkeleton, mComponent);
    }
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    outPose = {};
    outPose.Playback = mPlan.GetTrace().Players[0];
    return AnimationStatus::Success;
}

AnimationStatus PlayerRig::Advance(foundation::float64 seconds, PlayerPose& inoutCandidate) noexcept
{
    AnimationStatus status = mPlan.TryStage({&mClip, 1}, {}, seconds);
    if (status == AnimationStatus::Success)
    {
        status = animation::TryEvaluateComponentPose(mSkeleton, *mPlan.GetCandidateOrNull(), mComponent);
    }
    if (status == AnimationStatus::Success)
    {
        inoutCandidate.TipComponent = mComponent.GetJoints()[TIP_INDEX].Translation;
    }
    return status;
}

void PlayerRig::Publish(PlayerPose& inoutPose) noexcept
{
    if (mPlan.Commit() == true)
    {
        inoutPose.Playback = mPlan.GetTrace().Players[0];
    }
}
} // namespace ludus::world_demo
