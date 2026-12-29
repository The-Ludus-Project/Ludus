#include <ludus/animation/clip.hpp>
#include <ludus/animation/clip_player.hpp>
#include <ludus/animation/inspection.hpp>
#include <ludus/animation/modifiers.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/animation/pose_plan.hpp>
#include <ludus/animation/skeleton.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace
{
using namespace ludus::animation;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::usize;

// Both leaves sample one looping player. Fade to a zero-weight base (rest) and check the
// loop-start event on the second tick, when the first revision still evaluates both leaves.
bool VerifyInstalledTransition(const Skeleton& skeleton, const Clip& clip, const ClipEventRecord& loopStart) noexcept
{
    constexpr float64 STEP_SECONDS = 0.5;
    constexpr float64 START_SECONDS = 0.25;
    constexpr usize FINAL_TICK = 3;
    constexpr usize STATE_COUNT = 2;
    const PosePlayer player{ .Id = 1, .StartSeconds = START_SECONDS };
    const PoseLayer moving{ .Id = 1, .PlayerId = player.Id };
    const PoseLayer resting{ .Id = 2, .PlayerId = player.Id, .Weight = 0 };
    const ludus::foundation::StaticArray<PoseState, STATE_COUNT> states{{
        { .Id = 1, .Layers = {&moving, 1} },
        { .Id = 2, .Layers = {&resting, 1} },
    }};
    PoseTransition edge{ .Id = 1, .FromId = states[0].Id, .ToId = states[1].Id };
    const PoseProgram program
    {
        .Players = {&player, 1},
        .States = states,
        .Transitions = {&edge, 1},
        .InitialId = edge.FromId,
        .InputCount = 1,
        .EventCapacity = 1,
    };
    PosePlan plan;
    const ModifierSlot head{0, true};
    const PoseModifier aim{ .Id = 1, .Kind = ModifierKind::Aim, .Joints = {&head, 1} };
    const ModifierInput target{ .TargetWorld = { .Translation = {0, 1, 1} }, .PoleWorld = {0, 1, 0} };
    ModifierPipeline pipeline;
    constexpr float32 AIM_TOLERANCE = 1e-5F;
    PoseDiagnostic diagnostic;
    const bool shouldStop = true;
    for (usize exitTicks = 1; exitTicks <= 2; ++exitTicks)
    {
        edge.ExitSeconds = static_cast<float64>(exitTicks) * STEP_SECONDS;
        edge.DurationSeconds = static_cast<float64>(FINAL_TICK - exitTicks) * STEP_SECONDS;
        if (pipeline.TryPrepare(skeleton, {&aim, 1}) != AnimationStatus::Success ||
            plan.TryCompile(skeleton, {&clip, 1}, program, diagnostic) != AnimationStatus::Success)
        {
            return false;
        }
        for (usize tick = 1; tick <= FINAL_TICK; ++tick)
        {
            const ModifierTick clock{ .Tick = tick, .Seconds = static_cast<float32>(STEP_SECONDS) };
            if (plan.TryStage({&clip, 1}, {&shouldStop, 1}, STEP_SECONDS) != AnimationStatus::Success ||
                plan.GetCandidateOrNull() == nullptr ||
                pipeline.TryStage(skeleton, *plan.GetCandidateOrNull(), clock, {&target, 1}) !=
                    AnimationStatus::Success ||
                plan.Commit() == false || pipeline.Commit() == false ||
                pipeline.GetReports()[0].AngleError > AIM_TOLERANCE)
            {
                return false;
            }
            const PoseTrace trace = plan.GetTrace();
            const bool isHalfway = tick == 2 && exitTicks == 1;
            const float64 sampleSeconds = tick == 2 ? START_SECONDS : START_SECONDS + STEP_SECONDS;
            const float32 offset =
                tick == FINAL_TICK ? 0 : static_cast<float32>(sampleSeconds) * (isHalfway == true ? 0.5F : 1);
            const LocalPose* poseOrNull = pipeline.GetPoseOrNull();
            if (trace.TransitionId != (tick == exitTicks + 1 ? edge.Id : 0) ||
                trace.DestinationWeight != (isHalfway == true ? 0.5F : 1) || trace.Players.GetSize() != 1 ||
                trace.Players[0].GetTimeSeconds() != sampleSeconds || trace.Events.GetSize() != (tick == 2 ? 1 : 0) ||
                (tick == 2 && (trace.Events[0].EventId != loopStart.EventId || trace.Events[0].Cycle != 1)) ||
                poseOrNull == nullptr || poseOrNull->GetJoints()[1].Translation.Z != 2 + offset)
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace

bool ExerciseInstalledAnimation() noexcept
{
    using namespace ludus::animation;
    const ludus::foundation::StaticArray<SkeletonJointRecord, 2> joints{{
        { .JointId = 1, .ParentIndex = NO_PARENT_JOINT, .SubtreeEnd = 2, .RestLocal = { .Translation = {0, 1, 0} } },
        { .JointId = 2, .ParentIndex = 0, .SubtreeEnd = 2, .RestLocal = { .Translation = {0, 0, 2} } },
    }};
    Skeleton skeleton;
    LocalPose local;
    ComponentPose component;
    if (TryPrepareSkeleton(
            { .Identity = { .AuthoringId = 1, .Revision = 1 }, .Joints = {joints.GetData(), joints.GetSize()} },
            {},
            skeleton) != AnimationStatus::Success ||
        TryPrepareLocalPose(skeleton, local) != AnimationStatus::Success ||
        TryPrepareComponentPose(skeleton, component) != AnimationStatus::Success ||
        TryEvaluateComponentPose(skeleton, local, component) != AnimationStatus::Success)
    {
        return false;
    }
    JointInspection inspection{};
    if (TryInspectJoint(skeleton, local, &component, 1, inspection) != AnimationStatus::Success ||
        inspection.Depth != 1 || inspection.IsComponentCurrent == false ||
        component.GetJoints()[1].Translation.Y != 1 || component.GetJoints()[1].Translation.Z != 2)
    {
        return false;
    }

    // A two-sample looping clip on joint 2 with one loop-start event and a straight trajectory.
    const ludus::foundation::uint64 trackJointId = 2;
    const ludus::foundation::StaticArray<ludus::foundation::math::TransformTRS, 2> samples{{
        { .Translation = {0, 0, 2} },
        { .Translation = {0, 0, 3} },
    }};
    const ClipEventRecord loopStart{ .EventId = 5, .TimeSeconds = 0, .IsReversible = false };
    const ludus::foundation::StaticArray<RootTransform, 2> root{{
        {},
        { .Translation = {0, 0, 1} },
    }};
    Clip clip;
    ClipPlayer player;
    ClipEvent event{};
    ClipAdvanceResult result{};
    if (TryPrepareClip(
            {
                .Identity = { .AuthoringId = 1, .Revision = 1 },
                .DurationSeconds = 1,
                .SampleRateHertz = 1,
                .SampleCount = 2,
                .WrapMode = ClipWrapMode::Loop,
                .TrackJointIds = {&trackJointId, 1},
                .Samples = {samples.GetData(), samples.GetSize()},
                .Events = {&loopStart, 1},
                .RootMode = RootMotionMode::Full,
                .RootSamples = {root.GetData(), root.GetSize()},
                .RootEnd = root[1],
                .RootReferenceOffset = {},
            },
            skeleton,
            {},
            clip) != AnimationStatus::Success ||
        TryActivateClipPlayer(clip,
                              {
                                  .InstanceId = 1,
                                  .ActivationId = 1,
                                  .StartTimeSeconds = 0.5,
                                  .Rate = 1,
                              },
                              player) != AnimationStatus::Success ||
        TryAdvanceClipPlayer(clip, 1, {&event, 1}, player, result) != AnimationStatus::Success ||
        TrySampleClip(clip, player.GetTimeSeconds(), local) != AnimationStatus::Success)
    {
        return false;
    }
    return result.EventCount == 1 && event.Cycle == 1 && player.GetCycle() == 1 &&
           result.RootDelta.Translation.Z == 1 && local.GetJoints()[1].Translation.Z == 2.5F &&
           VerifyInstalledTransition(skeleton, clip, loopStart) == true;
}
