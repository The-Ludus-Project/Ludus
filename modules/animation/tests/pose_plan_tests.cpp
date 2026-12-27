#include "clip_fixtures.hpp"
#include "codec_fixtures.hpp"

#include <ludus/animation/pose_plan.hpp>

#include <limits>

namespace
{
using namespace ludus::animation;
using namespace ludus::animation::test;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
constexpr float32 TOLERANCE = 1e-5F;
constexpr usize MOVE = 11;
constexpr usize STOP = 12;
constexpr usize GROUNDED = 10;
constexpr usize AIRBORNE = 13;
constexpr usize WALK_TO_STOP = 20;
constexpr usize JUMP = 21;
constexpr float64 STEP = 0.125;

void Step(PosePlan& inoutPlan, BorrowedView<const Clip> clips, BorrowedView<const bool> flags, float64 seconds)
{
    REQUIRE(inoutPlan.TryStage(clips, flags, seconds) == AnimationStatus::Success);
    REQUIRE(inoutPlan.GetCandidateOrNull() != nullptr);
    REQUIRE(inoutPlan.Commit() == true);
    REQUIRE(inoutPlan.Commit() == false);
}

void RequireTransform(const math::TransformTRS& value, const math::TransformTRS& expected)
{
    REQUIRE(IsNear(value.Translation, expected.Translation, TOLERANCE));
    REQUIRE(IsNear(value.Scale, expected.Scale, TOLERANCE));
    REQUIRE(math::SameRotation(value.Rotation, expected.Rotation, TOLERANCE));
}

TEST_CASE("Pose plan normalizes a masked base and applies ordered overrides without changing ancestors",
          "[animation][plan]")
{
    const Skeleton skeleton = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    ClipSource source = MakeClipSource();
    StaticArray<Clip, 2> clips;
    clips[0] = PrepareClip(MakeClipPackage(source, ClipWrapMode::Clamp), skeleton);
    for (math::TransformTRS& sample : source.Samples)
    {
        const math::Quaternion rotation = sample.Rotation;
        sample.Rotation = {-rotation.X, -rotation.Y, -rotation.Z, -rotation.W};
        sample.Translation.X += 4;
    }
    clips[1] = PrepareClip(MakeClipPackage(source, ClipWrapMode::Clamp), skeleton);
    const StaticArray<PosePlayer, 2> players{{{ .Id = 1 }, { .Id = 2 }}};
    const StaticArray<PoseMaskEntry, 2> mask{{
        { .JointId = 200, .ShouldIncludeDescendants = true },
        { .JointId = 300, .Weight = 0.5F },
    }};
    constexpr usize COUNT = 4;
    StaticArray<PoseLayer, COUNT> layers{{
        { .Id = 1, .PlayerId = 1, .Weight = 0.25F, .Mask = mask },
        { .Id = 2, .PlayerId = 2, .Weight = 0.75F, .Mask = mask },
        { .Id = 3, .PlayerId = 1, .Operation = PoseOperation::Override, .Mask = mask },
        { .Id = 4, .PlayerId = 2, .Operation = PoseOperation::Override, .Mask = mask },
    }};
    const PoseState state{ .Id = MOVE, .Layers = layers, .RootPlayerId = 1 };
    PosePlan plan;
    PoseDiagnostic diagnostic;
    REQUIRE(plan.TryCompile(skeleton,
                            clips,
                            {
                                .Players = players,
                                .States = {&state, 1},
                                .InitialId = MOVE,
                            },
                            diagnostic) == AnimationStatus::Success);
    layers[0].Weight = 0;
    REQUIRE(plan.GetInstructions()[3].LayerId == 4);
    REQUIRE(plan.GetInstructions()[3].StateId == MOVE);
    REQUIRE(plan.GetInstructions()[3].PlayerIndex == 1);
    Step(plan, clips, {}, 0.5);
    const PoseTrace trace = plan.GetTrace();
    REQUIRE(trace.Events.GetSize() == 4);
    REQUIRE(trace.Players[0].GetTimeSeconds() == 0.5);
    REQUIRE(trace.Players[1].GetTimeSeconds() == 0.5);
    REQUIRE(IsNear(trace.RootDelta, MakeRootSample(1), TOLERANCE));
    const BorrowedView<const math::TransformTRS> joints = plan.GetPoseOrNull()->GetJoints();
    RequireTransform(joints[0], skeleton.GetJoints()[0].RestLocal);
    RequireTransform(joints[1], skeleton.GetJoints()[1].RestLocal);
    math::TransformTRS expected = MakeChainSample(ChainTrack::Elbow, 1);
    // Base x=4, halfway to 1, then halfway to 5. Opposite quaternion signs represent one rotation.
    expected.Translation.X = 3.75F;
    RequireTransform(joints[2], expected);
    RequireTransform(joints[3], skeleton.GetJoints()[3].RestLocal);
}

TEST_CASE("Local additives reconstruct a nonidentity reference and leave missing tracks at identity",
          "[animation][plan]")
{
    const Skeleton skeleton = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    ClipSource source = MakeClipSource();
    source.Samples[1] = skeleton.GetJoints()[2].RestLocal;
    const Clip clip = PrepareClip(MakeClipPackage(source, ClipWrapMode::Clamp), skeleton);
    const PosePlayer player{ .Id = 1 };
    const PoseMaskEntry mask{ .JointId = 300, .ShouldIncludeDescendants = true };
    PoseLayer layer
    {
        .Id = 1,
        .PlayerId = 1,
        .Operation = PoseOperation::AddLocal,
        .Mask = {&mask, 1},
        .ReferencePlayerId = 1,
    };
    const PoseState state{ .Id = MOVE, .Layers = {&layer, 1} };
    const PoseProgram program{ .Players = {&player, 1}, .States = {&state, 1}, .InitialId = MOVE };
    PosePlan plan;
    PoseDiagnostic diagnostic;
    REQUIRE(plan.TryCompile(skeleton, {&clip, 1}, program, diagnostic) == AnimationStatus::Success);
    Step(plan, {&clip, 1}, {}, 0);
    RequireTransform(plan.GetPoseOrNull()->GetJoints()[2], source.Samples[1]);
    Step(plan, {&clip, 1}, {}, 0.5);
    RequireTransform(plan.GetPoseOrNull()->GetJoints()[2], source.Samples[3]);
    RequireTransform(plan.GetPoseOrNull()->GetJoints()[3], skeleton.GetJoints()[3].RestLocal);
    layer.Weight = 0;
    REQUIRE(plan.TryCompile(skeleton, {&clip, 1}, program, diagnostic) == AnimationStatus::Success);
    Step(plan, {&clip, 1}, {}, 0.5);
    RequireTransform(plan.GetPoseOrNull()->GetJoints()[2], source.Samples[1]);
}

// Thanks to Rose, Guenter, Bodenheimer and Cohen, "Efficient Generation of Motion Transitions
// Using Spacetime Constraints", SIGGRAPH '96, §3.2, for the support-limb criterion. This fixture
// measures the uncorrected blend. See the acceptance references in Ludus #1179.
// The stance foot stays at the world origin. The actor advances 0.25 m over
// the first two ticks, then holds. During support the stop clip lowers the hip by 0.5 m and
// compensates at the foot. Both clips are aligned in component space throughout the overlap.
struct Walk final
{
    static constexpr usize STATE_COUNT = 4;
    static constexpr usize SAMPLE_VALUES = 4;
    Skeleton Rig;
    StaticArray<Clip, 2> Clips;
    StaticArray<PosePlayer, 2> Players{{{ .Id = 1 }, { .Id = 2 }}};
    PoseLayer Walking{ .Id = 101, .PlayerId = 1 };
    PoseLayer Stopping{ .Id = 102, .PlayerId = 2 };
    PoseLayer Jumping{ .Id = 103, .PlayerId = 1 };
    StaticArray<PoseState, STATE_COUNT> States{{
        { .Id = GROUNDED },
        { .Id = MOVE, .ParentId = GROUNDED, .Layers = {&Walking, 1}, .RootPlayerId = 1 },
        { .Id = STOP, .ParentId = GROUNDED, .Layers = {&Stopping, 1} },
        { .Id = AIRBORNE, .Layers = {&Jumping, 1} },
    }};
    StaticArray<PoseTransition, 2> Edges{{
        { .Id = WALK_TO_STOP, .FromId = MOVE, .ToId = STOP, .ExitSeconds = 0.25, .DurationSeconds = 0.5 },
        { .Id = JUMP, .FromId = GROUNDED, .ToId = AIRBORNE, .InputIndex = 1, .Priority = 99 },
    }};
    PoseProgram Program
    {
        .Players = Players,
        .States = States,
        .Transitions = Edges,
        .InitialId = MOVE,
        .InputCount = 2,
    };
    PoseDiagnostic Diagnostic;
    PosePlan Plan;

    Walk()
    {
        const StaticArray<SkeletonJointRecord, 2> joints{{
            { .JointId = 1, .SubtreeEnd = 2, .RestLocal = { .Translation = {0, 1, 0} } },
            { .JointId = 2, .ParentIndex = 0, .SubtreeEnd = 2, .RestLocal = { .Translation = {0, -1, 0} } },
        }};
        Rig = PrepareSkeleton(joints, 1);
        const StaticArray<uint64, 2> tracks{{1, 2}};
        StaticArray<math::TransformTRS, SAMPLE_VALUES> samples{{
            joints[0].RestLocal,
            joints[1].RestLocal,
            joints[0].RestLocal,
            { .Translation = {-0.25F, -1, 0} },
        }};
        const StaticArray<RootTransform, 2> root{{{}, { .Translation = {0.25F, 0, 0} }}};
        ClipEventRecord event{ .EventId = 31, .TimeSeconds = 0.375 };
        ClipPackage package
        {
            .Identity = {1, 1},
            .DurationSeconds = 2,
            .SampleRateHertz = 4,
            .SampleCount = 2,
            .TrackJointIds = tracks,
            .Samples = samples,
            .Events = {&event, 1},
            .RootMode = RootMotionMode::Full,
            .RootSamples = root,
            .RootEnd = root[1],
        };
        Clips[0] = PrepareClip(package, Rig);
        samples[0].Translation = {0, 0.5F, 0};
        samples[1].Translation = {-0.25F, -0.5F, 0};
        samples[2] = samples[0];
        samples[3] = samples[1];
        event = { .EventId = 32, .TimeSeconds = STEP };
        package.Identity.AuthoringId = 2;
        package.RootMode = RootMotionMode::None;
        package.RootSamples = {};
        package.RootEnd = {};
        Clips[1] = PrepareClip(package, Rig);
        Compile();
    }

    void Compile()
    {
        REQUIRE(Plan.TryCompile(Rig, Clips, Program, Diagnostic) == AnimationStatus::Success);
    }

    void Tick(bool shouldStop, bool shouldJump)
    {
        const StaticArray<bool, 2> flags{{shouldStop, shouldJump}};
        Step(Plan, Clips, flags, STEP);
    }
};

TEST_CASE("Walk to stop recooks exit and duration, preserving contact and fixed-step replay", "[animation][plan]")
{
    Walk walk;
    ComponentPose component;
    REQUIRE(TryPrepareComponentPose(walk.Rig, component) == AnimationStatus::Success);
    for (const usize exitTicks : {2U, 4U})
    {
        const usize durationTicks = exitTicks == 2 ? 4 : 2;
        walk.Edges[0].ExitSeconds = static_cast<float64>(exitTicks) * STEP;
        walk.Edges[0].DurationSeconds = static_cast<float64>(durationTicks) * STEP;
        for (const usize delay : {0U, 1U})
        {
            const usize first = exitTicks + 1 + delay;
            const usize last = first + durationTicks - 1;
            constexpr usize CAPACITY = 10;
            StaticArray<float32, CAPACITY> heights{};
            for (usize replay = 0; replay < 2; ++replay)
            {
                walk.Compile();
                RootTransform actor;
                usize deliveries = 0;
                for (usize tick = 1; tick <= last; ++tick)
                {
                    // A held request one tick early, or a fresh request one tick after eligibility.
                    walk.Tick(tick >= (delay == 0 ? exitTicks : first), false);
                    const PoseTrace trace = walk.Plan.GetTrace();
                    REQUIRE(trace.TransitionId == (tick == first ? WALK_TO_STOP : 0));
                    REQUIRE(trace.Path.GetSize() == 2);
                    REQUIRE(trace.Path[0] == GROUNDED);
                    REQUIRE(trace.Path[1] == (tick < first ? MOVE : STOP));
                    REQUIRE(trace.Exited.GetSize() == (tick == first ? 1 : 0));
                    REQUIRE(trace.Entered.GetSize() == trace.Exited.GetSize());
                    if (tick == first)
                    {
                        REQUIRE(trace.Exited[0] == MOVE);
                        REQUIRE(trace.Entered[0] == STOP);
                    }
                    for (const ClipEvent& event : trace.Events)
                    {
                        if (event.InstanceId == 2)
                        {
                            REQUIRE(event.EventId == 32);
                            REQUIRE(tick == first);
                            ++deliveries;
                        }
                        else
                        {
                            REQUIRE(tick < first);
                        }
                    }
                    REQUIRE(TryComposeRootTransforms(actor, trace.RootDelta, actor) == AnimationStatus::Success);
                    REQUIRE(actor.Translation.X == (tick == 1 ? 0.125F : 0.25F));
                    REQUIRE(TryEvaluateComponentPose(walk.Rig, *walk.Plan.GetPoseOrNull(), component) ==
                            AnimationStatus::Success);
                    REQUIRE(IsNear(component.GetJoints()[1].Translation + actor.Translation, {}, TOLERANCE));
                    const float32 fraction =
                        tick < first ? 0 : static_cast<float32>(tick - first + 1) / static_cast<float32>(durationTicks);
                    const float32 height = component.GetJoints()[0].Translation.Y;
                    REQUIRE(height == 1 - 0.5F * fraction);
                    if (tick >= first)
                    {
                        REQUIRE(trace.DestinationWeight == fraction);
                        REQUIRE(trace.Players[1].GetTimeSeconds() == static_cast<float64>(tick - first + 1) * STEP);
                    }
                    if (replay == 0)
                    {
                        heights[tick] = height;
                    }
                    REQUIRE(heights[tick] == height);
                }
                REQUIRE(deliveries == 1);
                REQUIRE(heights[last] == 0.5F);
            }
        }
    }
}

TEST_CASE("Ancestor override wins simultaneous input once and preserves a shared player", "[animation][plan]")
{
    Walk walk;
    for (usize replay = 0; replay < 2; ++replay)
    {
        walk.Compile();
        walk.Tick(false, false);
        walk.Tick(false, false);
        walk.Tick(true, true);
        const PoseTrace trace = walk.Plan.GetTrace();
        REQUIRE(trace.TransitionId == JUMP);
        REQUIRE(trace.Path.GetSize() == 1);
        REQUIRE(trace.Path[0] == AIRBORNE);
        REQUIRE(trace.Exited.GetSize() == 2);
        REQUIRE(trace.Exited[0] == MOVE);
        REQUIRE(trace.Exited[1] == GROUNDED);
        REQUIRE(trace.Entered.GetSize() == 1);
        REQUIRE(trace.Entered[0] == AIRBORNE);
        REQUIRE(trace.Players[0].GetTimeSeconds() == 0.375);
        REQUIRE(trace.Players[1].IsActive() == false);
        REQUIRE(trace.Events.GetSize() == 1);
        REQUIRE(trace.Events[0].EventId == 31);
    }
}

TEST_CASE("An untracked additive differs from an explicit rest key against a named frame", "[animation][plan]")
{
    const StaticArray<SkeletonJointRecord, 2> joints{{
        { .JointId = 1, .SubtreeEnd = 2 },
        { .JointId = 2, .ParentIndex = 0, .SubtreeEnd = 2 },
    }};
    const Skeleton rig = PrepareSkeleton(joints, 1);
    const StaticArray<uint64, 2> tracks{{1, 2}};
    StaticArray<math::TransformTRS, 2> samples{};
    samples[1].Translation.X = 2;
    ClipPackage package
    {
        .Identity = {1, 1},
        .DurationSeconds = 1,
        .SampleRateHertz = 1,
        .SampleCount = 1,
        .TrackJointIds = tracks,
        .Samples = samples,
    };
    StaticArray<Clip, 2> clips;
    clips[1] = PrepareClip(package, rig);
    samples[1] = {};
    package.Identity.AuthoringId = 2;
    const StaticArray<PosePlayer, 2> players{{{ .Id = 1 }, { .Id = 2 }}};
    const PoseLayer additive{ .Id = 1, .PlayerId = 1, .Operation = PoseOperation::AddLocal, .ReferencePlayerId = 2 };
    const PoseState state{ .Id = MOVE, .Layers = {&additive, 1} };
    const PoseProgram program{ .Players = players, .States = {&state, 1}, .InitialId = MOVE };
    PosePlan plan;
    PoseDiagnostic diagnostic;
    CompressedClipDecoder decoder;
    REQUIRE(TryPrepareCompressedClipDecoder(2, decoder) == AnimationStatus::Success);
    LocalPose decoded;
    REQUIRE(TryPrepareLocalPose(rig, decoded) == AnimationStatus::Success);
    for (const usize count : {1U, 2U})
    {
        package.TrackJointIds = {tracks.GetData(), count};
        package.Samples = {samples.GetData(), count};
        clips[0] = PrepareClip(package, rig);
        const CompressedClip compressed = AdmitPackage(CookPackage(clips[0], rig), rig);
        REQUIRE(decoder.TrySampleClip(compressed, STEP, decoded) == AnimationStatus::Success);
        REQUIRE(compressed.GetTrackCount() == count);
        REQUIRE(decoded.GetJoints()[1].Translation.X == 0);
        REQUIRE(plan.TryCompile(rig, clips, program, diagnostic) == AnimationStatus::Success);
        Step(plan, clips, {}, STEP);
        REQUIRE(plan.GetTrace().Players[1].IsActive() == false);
        REQUIRE(plan.GetPoseOrNull()->GetJoints()[1].Translation.X == (count == 1 ? 0 : -2));
    }
}

TEST_CASE("Pose buffer budget includes the overlap and rejects a short recook", "[animation][plan]")
{
    Walk walk;
    const PosePlanCapacity capacity = walk.Plan.GetCapacity();
    REQUIRE(capacity.PoseBuffers == PLAN_FIXED_POSES + 2);
    REQUIRE(capacity.ActivePlayers == 2);
    REQUIRE(capacity.ScratchBytes ==
            capacity.PoseBuffers * 2 * sizeof(math::TransformTRS) + 3 * walk.Program.EventCapacity * sizeof(ClipEvent));
    walk.Program.MaxPoseBuffers = capacity.PoseBuffers;
    walk.Compile();
    walk.Tick(false, false);
    --walk.Program.MaxPoseBuffers;
    REQUIRE(walk.Plan.TryCompile(walk.Rig, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::BudgetExceeded);
    REQUIRE(walk.Plan.GetTrace().Players[0].GetTimeSeconds() == STEP);
    REQUIRE(walk.Plan.GetTrace().RootPlayerId == 1);
    walk.Tick(false, false);
    walk.Tick(true, false);
    REQUIRE(walk.Plan.GetTrace().RootPlayerId == 0);
    REQUIRE(walk.Plan.GetTrace().Players[0].IsActive() == true);
    REQUIRE(walk.Plan.GetTrace().Players[1].IsActive() == true);
}

TEST_CASE("Invalid final joint rolls back transition, earlier joints and event crossings", "[animation][plan]")
{
    const Skeleton rig = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    ClipSource source = MakeClipSource();
    source.TrackJointIds[1] = 400;
    source.Samples[3].Scale.X = MAX_JOINT_SCALE;
    const Clip clip = PrepareClip(MakeClipPackage(source, ClipWrapMode::Clamp), rig);
    const PosePlayer player{ .Id = 1 };
    const PoseLayer base{ .Id = 1, .PlayerId = 1 };
    const StaticArray<PoseLayer, 2> layers{{
        { .Id = 2, .PlayerId = 1 },
        { .Id = 3, .PlayerId = 1, .Operation = PoseOperation::AddLocal },
    }};
    const StaticArray<PoseState, 2> states{{
        { .Id = MOVE, .Layers = {&base, 1} },
        { .Id = STOP, .Layers = layers },
    }};
    const PoseTransition transition{ .Id = WALK_TO_STOP, .FromId = MOVE, .ToId = STOP };
    const PoseProgram program
    {
        .Players = {&player, 1},
        .States = states,
        .Transitions = {&transition, 1},
        .InitialId = MOVE,
        .InputCount = 1,
    };
    PosePlan plan;
    PoseDiagnostic diagnostic;
    REQUIRE(plan.TryCompile(rig, {&clip, 1}, program, diagnostic) == AnimationStatus::Success);
    const bool shouldStop = true;
    const uint64 revision = plan.GetPoseOrNull()->GetRevision();
    REQUIRE(plan.TryStage({&clip, 1}, {&shouldStop, 1}, 0.5) == AnimationStatus::UnsupportedScale);
    REQUIRE(plan.Commit() == false);
    RequireTransform(plan.GetPoseOrNull()->GetJoints()[0], rig.GetJoints()[0].RestLocal);
    REQUIRE(plan.GetPoseOrNull()->GetRevision() == revision);
    REQUIRE(plan.GetTrace().Path[0] == MOVE);
    REQUIRE(plan.GetTrace().Players[0].GetTimeSeconds() == 0);
    REQUIRE(plan.GetTrace().Events.IsEmpty() == true);
    Step(plan, {&clip, 1}, {&shouldStop, 1}, 1);
    REQUIRE(plan.GetTrace().TransitionId == WALK_TO_STOP);
    REQUIRE(plan.GetTrace().Events.GetSize() == 3);
    REQUIRE(plan.GetTrace().Events[0].EventId == EVENT_QUARTER);
}

TEST_CASE("Sibling rules break ties by authored ID independent of table order", "[animation][plan]")
{
    Walk walk;
    walk.Edges[1].FromId = MOVE;
    walk.Edges[1].Priority = 0;
    walk.Edges[0].ExitSeconds = 0;
    walk.Edges[0].DurationSeconds = 0;
    for (usize pass = 0; pass < 2; ++pass)
    {
        walk.Compile();
        walk.Tick(true, true);
        REQUIRE(walk.Plan.GetTrace().TransitionId == WALK_TO_STOP);
        REQUIRE(walk.Plan.GetTrace().DestinationWeight == 1);
        REQUIRE(walk.Plan.GetTrace().Players[0].IsActive() == false);
        REQUIRE(walk.Plan.GetTrace().Players[1].GetActivationId() == 1);
        const PoseTransition first = walk.Edges[0];
        walk.Edges[0] = walk.Edges[1];
        walk.Edges[1] = first;
    }
    walk.Edges[0].Priority = 1;
    walk.Compile();
    walk.Tick(true, true);
    REQUIRE(walk.Plan.GetTrace().TransitionId == JUMP);
}

TEST_CASE("Bad masks, foreign skeletons and invalid snapshots fail before publication", "[animation][plan]")
{
    Walk walk;
    PoseMaskEntry mask{ .JointId = 99 };
    walk.Walking.Mask = {&mask, 1};
    REQUIRE(walk.Plan.TryCompile(walk.Rig, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::InvalidArgument);
    REQUIRE(walk.Diagnostic.Field == PoseField::Mask);
    REQUIRE(walk.Diagnostic.Id == walk.Walking.Id);
    mask.JointId = 1;
    mask.Weight = -1;
    REQUIRE(walk.Plan.TryCompile(walk.Rig, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::InvalidArgument);
    mask.Weight = 1;
    const StaticArray<SkeletonJointRecord, 2> joints{{
        { .JointId = 1, .SubtreeEnd = 2 },
        { .JointId = 2, .ParentIndex = 0, .SubtreeEnd = 2 },
    }};
    const Skeleton other = PrepareSkeleton(joints, 2);
    REQUIRE(walk.Plan.TryCompile(other, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::IncompatibleSkeleton);
    const StaticArray<bool, 2> flags{};
    REQUIRE(walk.Plan.TryStage(walk.Clips, flags, STEP) == AnimationStatus::Success);
    REQUIRE(walk.Plan.TryStage(walk.Clips, {nullptr, 2}, STEP) == AnimationStatus::InvalidArgument);
    REQUIRE(walk.Plan.Commit() == false);
    REQUIRE(walk.Plan.TryStage(walk.Clips, flags, -STEP) == AnimationStatus::InvalidArgument);
    REQUIRE(walk.Plan.GetTrace().Players[0].GetTimeSeconds() == 0);
    walk.Tick(false, false);
    REQUIRE(walk.Plan.GetTrace().Players[0].GetTimeSeconds() == STEP);
}

TEST_CASE("Interruptions retain one composed snapshot and discarded candidates never advance", "[animation][plan]")
{
    Walk walk;
    walk.Edges[1].DurationSeconds = 0.5;
    walk.Compile();
    walk.Tick(false, false);
    walk.Tick(false, false);
    walk.Tick(true, false);
    const usize buffers = walk.Plan.GetCapacity().PoseBuffers;
    REQUIRE(walk.Plan.GetPoseOrNull()->GetJoints()[0].Translation.Y == 0.875F);
    const StaticArray<bool, 2> flags{{false, true}};
    REQUIRE(walk.Plan.TryStage(walk.Clips, flags, STEP) == AnimationStatus::Success);
    REQUIRE(walk.Plan.GetTrace().Path[1] == STOP);
    walk.Tick(false, true);
    REQUIRE(walk.Plan.GetPoseOrNull()->GetJoints()[0].Translation.Y == 0.90625F);
    walk.Tick(false, false);
    REQUIRE(walk.Plan.GetPoseOrNull()->GetJoints()[0].Translation.Y == 0.9375F);
    REQUIRE(walk.Plan.GetCapacity().PoseBuffers == buffers);
}

TEST_CASE("Invalid recooks report authored IDs and leave the accepted plan playable", "[animation][plan]")
{
    Walk walk;
    walk.Tick(false, false);
    walk.Edges[0].DurationSeconds = std::numeric_limits<float64>::infinity();
    REQUIRE(walk.Plan.TryCompile(walk.Rig, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::InvalidHierarchy);
    REQUIRE(walk.Diagnostic.Id == WALK_TO_STOP);
    REQUIRE(walk.Diagnostic.Field == PoseField::DurationSeconds);
    walk.Edges[0].DurationSeconds = 0;
    walk.Edges[0].ToId = 999;
    REQUIRE(walk.Plan.TryCompile(walk.Rig, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::InvalidHierarchy);
    REQUIRE(walk.Diagnostic.Id == WALK_TO_STOP);
    REQUIRE(walk.Diagnostic.Field == PoseField::Transition);
    walk.Edges[0].ToId = STOP;
    walk.Edges[0].ExitSeconds = 0;
    walk.Edges[1].FromId = STOP;
    walk.Edges[1].ToId = MOVE;
    REQUIRE(walk.Plan.TryCompile(walk.Rig, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::InvalidHierarchy);
    REQUIRE(walk.Diagnostic.Field == PoseField::Transition);
    walk.Edges[1].ExitSeconds = 1;
    REQUIRE(walk.Plan.TryCompile(walk.Rig, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::InvalidHierarchy);
    REQUIRE(walk.Diagnostic.Field == PoseField::State);
    REQUIRE(walk.Diagnostic.Id == AIRBORNE);
    walk.Program.EventCapacity = MAX_PLAN_EVENTS + 1;
    REQUIRE(walk.Plan.TryCompile(walk.Rig, walk.Clips, walk.Program, walk.Diagnostic) ==
            AnimationStatus::BudgetExceeded);
    walk.Tick(false, false);
    walk.Tick(true, false);
    REQUIRE(walk.Plan.GetTrace().TransitionId == WALK_TO_STOP);
    REQUIRE(walk.Plan.GetTrace().DestinationWeight == 0.25F);
}

TEST_CASE("Overflow and stale clips reject the entire tick and allow a shorter retry", "[animation][plan]")
{
    const Skeleton skeleton = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    const ClipSource source = MakeClipSource();
    const Clip clip = PrepareClip(MakeClipPackage(source, ClipWrapMode::Clamp), skeleton);
    const Clip other = PrepareClip(MakeClipPackage(source, ClipWrapMode::Loop), skeleton);
    const PosePlayer player{ .Id = 1 };
    const PoseLayer layer{ .Id = 1, .PlayerId = 1 };
    const PoseState state{ .Id = 1, .Layers = {&layer, 1} };
    const PoseProgram program{ .Players = {&player, 1}, .States = {&state, 1}, .InitialId = 1, .EventCapacity = 1 };
    PosePlan plan;
    PoseDiagnostic diagnostic;
    REQUIRE(plan.TryCompile(skeleton, {&clip, 1}, program, diagnostic) == AnimationStatus::Success);
    Step(plan, {&clip, 1}, {}, STEP);
    const uint64 revision = plan.GetPoseOrNull()->GetRevision();
    REQUIRE(plan.TryStage({&clip, 1}, {}, 0.5) == AnimationStatus::EventCapacityExceeded);
    REQUIRE(plan.Commit() == false);
    REQUIRE(plan.TryStage({&other, 1}, {}, STEP) == AnimationStatus::IncompatibleClip);
    REQUIRE(plan.GetCandidateOrNull() == nullptr);
    REQUIRE(plan.GetTrace().Players[0].GetTimeSeconds() == STEP);
    REQUIRE(plan.GetPoseOrNull()->GetRevision() == revision);
    Step(plan, {&clip, 1}, {}, STEP);
    REQUIRE(plan.GetTrace().Events.GetSize() == 1);
    REQUIRE(plan.GetTrace().Events[0].EventId == EVENT_QUARTER);
}
} // namespace
