#include "clip_fixtures.hpp"

#include <ludus/animation/modifiers.hpp>
#include <ludus/animation/pose_plan.hpp>

#include <limits>

namespace
{
using namespace ludus::animation;
using namespace ludus::animation::test;
using ludus::foundation::StaticArray;
using math::Vector3;
constexpr usize BONE_SLOTS = 3;
constexpr StaticArray<ModifierSlot, BONE_SLOTS> LEFT{{{1, true}, {2, true}, {3, true}}};
constexpr Vector3 X{1, 0, 0};
constexpr Vector3 Y{0, 1, 0};
constexpr Vector3 Z{0, 0, 1};
constexpr float32 ERROR_LIMIT = 0.00002F;
constexpr float32 STEP = 0.125F;
constexpr Vector3 SOLE{0.1F, -0.125F, 0};

Skeleton MakeBiped()
{
    const StaticArray<SkeletonJointRecord, BRANCH_JOINT_COUNT> joints{{
        { .JointId = 1, .SubtreeEnd = 7 },
        { .JointId = 2, .ParentIndex = 0, .SubtreeEnd = 4, .RestLocal = { .Translation = {-0.25F, 0, 0} } },
        { .JointId = 3, .ParentIndex = 1, .SubtreeEnd = 4, .RestLocal = { .Translation = -Y } },
        { .JointId = 4, .ParentIndex = 2, .SubtreeEnd = 4, .RestLocal = { .Translation = -Y } },
        { .JointId = 5, .ParentIndex = 0, .SubtreeEnd = 7, .RestLocal = { .Translation = {0.25F, 0, 0} } },
        { .JointId = 6, .ParentIndex = 4, .SubtreeEnd = 7, .RestLocal = { .Translation = -Y } },
        { .JointId = 7, .ParentIndex = 5, .SubtreeEnd = 7, .RestLocal = { .Translation = -Y } },
    }};
    return PrepareSkeleton(joints, BRANCH_AUTHORING_ID);
}

struct Rig final
{
    Skeleton Bones = MakeBiped();
    LocalPose Authored;
    ComponentPose Component;
    ModifierPipeline Pipeline;
    ModifierTick Tick{ .Seconds = STEP };

    Rig()
    {
        REQUIRE(TryPrepareLocalPose(Bones, Authored) == AnimationStatus::Success);
        REQUIRE(TryPrepareComponentPose(Bones, Component) == AnimationStatus::Success);
    }

    void Prepare(const PoseModifier& operation)
    {
        REQUIRE(Pipeline.TryPrepare(Bones, {&operation, 1}) == AnimationStatus::Success);
    }

    ModifierReport Run(const ModifierInput& input)
    {
        ++Tick.Tick;
        REQUIRE(Pipeline.TryStage(Bones, Authored, Tick, {&input, 1}) == AnimationStatus::Success);
        REQUIRE(Pipeline.Commit() == true);
        REQUIRE(TryEvaluateComponentPose(Bones, *Pipeline.GetPoseOrNull(), Component) == AnimationStatus::Success);
        return Pipeline.GetReports()[0];
    }
};

TEST_CASE("Aim respects offset, swing, twist, weight and singular inputs", "[animation][modifiers]")
{
    Rig rig;
    const ModifierSlot head{0, true};
    PoseModifier aim{ .Id = 1, .Kind = ModifierKind::Aim, .Joints = {&head, 1} };
    rig.Prepare(aim);
    ModifierInput input{};
    REQUIRE(rig.Run(input).Result == SolveResult::Degenerate);
    input.TargetWorld.Translation = -X;
    REQUIRE(rig.Run(input).AngleError < ERROR_LIMIT);
    input.Weight = 0.5F;
    REQUIRE(math::Abs(rig.Run(input).AngleError - QUARTER_TURN) < ERROR_LIMIT);
    input.Weight = 1;
    aim.Settings.SwingLimit = 0.5F;
    aim.Settings.TwistLimit = 0.25F;
    rig.Prepare(aim);
    input.TargetWorld.Translation = Y;
    REQUIRE(math::Abs(rig.Run(input).AngleError - (QUARTER_TURN - 0.5F)) < ERROR_LIMIT);
    input.TargetWorld.Translation = X;
    REQUIRE(math::Abs(rig.Run(input).RollError - (QUARTER_TURN - 0.25F)) < ERROR_LIMIT);
    REQUIRE(
        math::SameRotation(rig.Pipeline.GetPoseOrNull()->GetJoints()[0].Rotation, MakeRotation(X, 0.25F), ERROR_LIMIT));
    aim.Settings.OffsetLocal = Y * 0.2F;
    aim.Settings.SwingLimit = math::kPiF;
    rig.Prepare(aim);
    input.TargetWorld.Translation = Y * 2;
    input.PoleWorld = {};
    REQUIRE(rig.Run(input).AngleError < ERROR_LIMIT);
    input.TargetWorld.Translation = Y * 0.1F;
    REQUIRE(rig.Run(input).Result == SolveResult::Unreachable);
}

TEST_CASE("Weighted aim follows the same swing arc for either roll direction", "[animation][modifiers]")
{
    Rig rig;
    const ModifierSlot head{0, true};
    PoseModifier aim{ .Id = 1, .Kind = ModifierKind::Aim, .Joints = {&head, 1} };
    rig.Prepare(aim);
    ModifierInput input{ .TargetWorld = { .Translation = Y } };
    for (const float32 sign : {-1.0F, 1.0F})
    {
        input.PoleWorld = Z * sign;
        for (const float32 weight : {0.0F, 0.5F, 1.0F})
        {
            input.Weight = weight;
            const ModifierReport report = rig.Run(input);
            const math::Affine3& joint = rig.Component.GetJoints()[0];
            const float32 angle = QUARTER_TURN * weight;
            const Vector3 forward{math::Cos(angle), math::Sin(angle), 0};
            const Vector3 up = Cross(Z, forward) * math::Cos(angle) + input.PoleWorld * math::Sin(angle);
            CHECK(Length(joint.Columns[0] - forward) < ERROR_LIMIT);
            CHECK(Length(joint.Columns[1] - up) < ERROR_LIMIT);
            CHECK(math::Abs(report.AngleError - (QUARTER_TURN - angle)) < ERROR_LIMIT);
        }
    }
    aim.Settings.SwingLimit = QUARTER_TURN * 0.5F;
    aim.Settings.TwistLimit = 0.5F;
    rig.Prepare(aim);
    input.PoleWorld = Z;
    input.Weight = 0.5F;
    const ModifierReport limited = rig.Run(input);
    CHECK(math::Abs(limited.AngleError - (QUARTER_TURN - aim.Settings.SwingLimit * input.Weight)) < ERROR_LIMIT);
    CHECK(math::Abs(rig.Component.GetJoints()[0].Columns[1].Z - math::Sin(aim.Settings.TwistLimit * input.Weight)) <
          ERROR_LIMIT);
}

TEST_CASE("Weighted aim swings the offset target point under a rotated parent", "[animation][modifiers]")
{
    Rig rig;
    const ModifierSlot head{1, true};
    PoseModifier aim{ .Id = 1, .Kind = ModifierKind::Aim, .Joints = {&head, 1} };
    aim.Settings.OffsetLocal = Y;
    const math::Quaternion parent = MakeRotation(X, QUARTER_TURN);
    REQUIRE(rig.Authored.TrySetJoint(0, { .Rotation = parent }) == AnimationStatus::Success);
    rig.Prepare(aim);
    const Vector3 origin = Rotate(parent, rig.Authored.GetJoints()[1].Translation);
    const Vector3 target = origin + Rotate(parent, Y - X);
    ModifierInput input{ .Weight = 0.5F, .TargetWorld = { .Translation = target }, .PoleWorld = Rotate(parent, Z) };
    rig.Run(input);
    // The offset point X + Y swings to -X + Y. Halfway it lies on parent-space +Y.
    const Vector3 point = aim.Settings.OffsetLocal + X;
    const Vector3 midpoint = origin + Rotate(parent, Y * math::Sqrt(2.0F));
    CHECK(Length(TransformPoint(rig.Component.GetJoints()[1], point) - midpoint) < ERROR_LIMIT);
    input.Weight = 1;
    CHECK(rig.Run(input).AngleError < ERROR_LIMIT);
    CHECK(Length(TransformPoint(rig.Component.GetJoints()[1], point) - target) < ERROR_LIMIT);
}

TEST_CASE("An offset aim ray can reach a tangent point in front of its local origin", "[animation][modifiers]")
{
    Rig rig;
    const ModifierSlot head{0, true};
    PoseModifier aim
    {
        .Id = 1,
        .Kind = ModifierKind::Aim,
        .Joints = {&head, 1},
        .Settings =
        {
            .OffsetLocal = {-1, 1, 0},
        },
    };
    rig.Prepare(aim);
    const ModifierInput input{ .TargetWorld = { .Translation = Z } };
    const ModifierReport result = rig.Run(input);
    REQUIRE(result.Result == SolveResult::Reached);
    REQUIRE(result.AngleError < ERROR_LIMIT);
    const math::Affine3& joint = rig.Component.GetJoints()[0];
    const Vector3 pivot = TransformPoint(joint, aim.Settings.OffsetLocal);
    REQUIRE(Length(pivot + joint.Columns[0] - Z) < ERROR_LIMIT);
    aim.Settings.OffsetLocal = {1, 1, 0};
    rig.Prepare(aim);
    REQUIRE(rig.Run(input).Result == SolveResult::Unreachable);
}

TEST_CASE("Two-bone preserves FK lengths at folds, extension and unreachable targets", "[animation][modifiers]")
{
    Rig rig;
    PoseModifier solve
    {
        .Id = 1,
        .Kind = ModifierKind::TwoBone,
        .Joints = LEFT,
        .Settings =
        {
            .ShouldOrientTip = true,
        },
    };
    rig.Prepare(solve);
    const Vector3 shoulder = rig.Authored.GetJoints()[1].Translation;
    ModifierInput input
    {
        .TargetWorld =
        {
            .Translation = shoulder,
            .Rotation = MakeRotation(X, 0.4F),
        },
        .PoleWorld = -Y,
    };
    REQUIRE(rig.Run(input).PositionError < ERROR_LIMIT);
    input.TargetWorld.Translation = shoulder + Y * 2;
    REQUIRE(rig.Run(input).PositionError < ERROR_LIMIT);
    input.TargetWorld.Translation = shoulder + Y * 3;
    const ModifierReport far = rig.Run(input);
    REQUIRE(far.Result == SolveResult::Unreachable);
    REQUIRE(math::Abs(far.PositionError - 1) < ERROR_LIMIT);
    REQUIRE(far.AngleError < ERROR_LIMIT);
    REQUIRE(rig.Authored.TrySetJoint(3, { .Translation = -Y * 0.5F }) == AnimationStatus::Success);
    input.TargetWorld.Translation = shoulder;
    REQUIRE(math::Abs(rig.Run(input).PositionError - 0.5F) < ERROR_LIMIT);
    REQUIRE(rig.Authored.TrySetJoint(3, {}) == AnimationStatus::Success);
    REQUIRE(rig.Run(input).Result == SolveResult::Degenerate);
    REQUIRE(rig.Authored.TrySetJoint(0, { .Scale = {1, 2, 1} }) == AnimationStatus::Success);
    REQUIRE(rig.Run(input).Result == SolveResult::UnsupportedScale);
}

// Thanks to Mukai, "Modeling Ranges of Limb Motion for Real-Time Inverse Kinematics",
// SIGGRAPH Asia 2011 poster, Fig. 5 (Ludus #1180). Use two authored swivel intervals
// instead of fitting an anatomical workspace.
TEST_CASE("Wrist direction selects an elbow arc through clamp, release and reset", "[animation][modifiers]")
{
    Rig rig;
    rig.Prepare({ .Id = 1, .Kind = ModifierKind::TwoBone, .Joints = LEFT, .Settings = { .SoftDistance = 0.1F } });
    const Vector3 shoulder = rig.Authored.GetJoints()[1].Translation;
    constexpr float32 DISTANCE = 1.95F;
    const float32 radius = 2 - 0.1F * static_cast<float32>(math::Exp(-0.5));
    const float32 arc = math::Sqrt(1 - radius * radius * 0.25F);
    for (const Vector3 direction : {X, -Y})
    {
        ModifierInput input
        {
            .TargetWorld = { .Translation = shoulder + direction * DISTANCE },
            .MinimumSwivel = -0.3F,
            .MaximumSwivel = direction == X ? 0.2F : 0.5F,
        };
        for (int replay = 0; replay < 2; ++replay)
        {
            Vector3 previous{};
            for (int sample = 0; sample <= 16; ++sample)
            {
                rig.Tick.ShouldReset = sample == 0;
                const float32 turn =
                    0.1F * static_cast<float32>(8 - math::Abs(static_cast<float32>(sample - 8))) - 0.2F;
                input.PoleWorld = Rotate(MakeRotation(direction, turn), Z);
                const ModifierReport report = rig.Run(input);
                const float32 expected = math::Min(turn, input.MaximumSwivel);
                const Vector3 bend = Rotate(MakeRotation(direction, expected), Z);
                const Vector3 elbow = rig.Component.GetJoints()[2].Translation - shoulder;
                const Vector3 wrist = rig.Component.GetJoints()[3].Translation - shoulder;
                REQUIRE(math::Abs(report.Swivel - expected) < ERROR_LIMIT);
                REQUIRE(Length(elbow - (direction * (radius * 0.5F) + bend * arc)) < ERROR_LIMIT);
                REQUIRE(Length(wrist - direction * radius) < ERROR_LIMIT);
                REQUIRE(math::Abs(report.PositionError - (DISTANCE - radius)) < ERROR_LIMIT);
                REQUIRE(math::Abs(Length(elbow) - 1) < ERROR_LIMIT);
                REQUIRE(math::Abs(Length(wrist - elbow) - 1) < ERROR_LIMIT);
                if (sample != 0)
                {
                    REQUIRE(Length(elbow - previous) < 0.04F);
                }
                previous = elbow;
            }
            input.PoleWorld = direction + Z * 1e-8F;
            REQUIRE(math::Abs(rig.Run(input).Swivel + 0.2F) < ERROR_LIMIT);
            rig.Tick.ShouldReset = true;
            REQUIRE(math::Abs(rig.Run(input).Swivel) < ERROR_LIMIT);
        }
    }
}

// Thanks to Badler, O'Rourke and Kaufman, "Special Problems in Human Movement Simulation",
// SIGGRAPH 1980, pp. 193–194, for separating surface orientation and contact point constraints.
TEST_CASE("A planted offset sole follows a moving platform until the ankle limit and releases",
          "[animation][modifiers]")
{
    Rig rig;
    rig.Prepare(
    {
        .Id = 1,
        .Kind = ModifierKind::Contact,
        .Joints = LEFT,
        .Settings = { .OffsetLocal = SOLE, .SwingLimit = 0.4F, .RampSeconds = 2 * STEP },
    });
    const Vector3 anchor{-0.25F, 0, 0};
    ModifierInput input{};
    ContactQuery& query = input.Query;
    query =
    {
        .HasHit = true,
        .Tick = 1,
        .PlatformId = 7,
        .Generation = 2,
        .PlatformToWorld = { .Translation = {0, -1.7F, 0} },
        .PointWorld = anchor - Y * 1.7F,
        .Window = 1,
        .RelativeSpeed = 2,
    };
    REQUIRE(rig.Run(input).Phase == ContactPhase::Free);
    query.RelativeSpeed = 0;
    ++query.Tick;
    REQUIRE(rig.Run(input).Phase == ContactPhase::Planting);
    query.Window = 0.5F;
    query.PointWorld = X;
    Vector3 previousKnee{};
    Vector3 previousAnkle{};
    for (int index = 0; index <= 9; ++index)
    {
        const float32 angle = static_cast<float32>(index) * 0.05F;
        query.PlatformToWorld.Rotation = MakeRotation(Z, angle);
        query.PlatformToWorld.Translation.X = angle * 0.1F;
        ++query.Tick;
        const ModifierReport report = rig.Run(input);
        const Vector3 expected = query.PlatformToWorld.Translation + Rotate(query.PlatformToWorld.Rotation, anchor);
        const math::Affine3& ankle = rig.Component.GetJoints()[3];
        const Vector3 knee = rig.Component.GetJoints()[2].Translation;
        REQUIRE(report.Phase == ContactPhase::Planted);
        REQUIRE(Length(TransformPoint(ankle, SOLE) - expected) < ERROR_LIMIT);
        REQUIRE(report.PositionError < ERROR_LIMIT);
        REQUIRE(Length(ankle.Columns[1] - Rotate(MakeRotation(Z, math::Min(angle, 0.4F)), Y)) < ERROR_LIMIT);
        REQUIRE(math::Abs(report.AngleError - math::Max(0.0F, angle - 0.4F)) < ERROR_LIMIT);
        if (index > 0)
        {
            REQUIRE(Length(knee - previousKnee) < 0.1F);
            REQUIRE(Length(ankle.Translation - previousAnkle) < 0.1F);
        }
        previousKnee = knee;
        previousAnkle = ankle.Translation;
    }
    SECTION("replacement")
    {
        ++query.Generation;
        ++query.Tick;
        query.PlatformToWorld.Translation = X * 100;
    }
    SECTION("lost hit")
    {
        query.HasHit = false;
    }
    SECTION("out of reach")
    {
        ++query.Tick;
        rig.Tick.ComponentToWorld.Translation = X * 5;
    }
    SECTION("stale query") {}
    SECTION("slipping")
    {
        ++query.Tick;
        query.RelativeSpeed = 4;
    }
    REQUIRE(rig.Run(input).Phase == ContactPhase::Releasing);
    REQUIRE(rig.Run(input).Phase == ContactPhase::Free);
    REQUIRE(rig.Component.GetJoints()[3].Translation == Vector3{-0.25F, -2, 0});
}

TEST_CASE("Moving support releases inside the folded reach of an unequal leg", "[animation][modifiers]")
{
    Rig rig;
    constexpr float32 SLACK = 0.125F;
    REQUIRE(rig.Authored.TrySetJoint(3, { .Translation = -Y * 0.5F }) == AnimationStatus::Success);
    rig.Prepare({ .Id = 1, .Kind = ModifierKind::Contact, .Joints = LEFT, .Settings = { .ReachSlack = SLACK } });
    ModifierInput input{};
    ContactQuery& query = input.Query;
    const Vector3 hip = rig.Authored.GetJoints()[1].Translation;
    query = { .HasHit = true, .Tick = 1, .PointWorld = hip - Y, .Window = 1 };
    REQUIRE(rig.Run(input).Phase == ContactPhase::Planted);
    ++query.Tick;
    query.PlatformToWorld.Translation = Y * (0.5F + SLACK);
    const ModifierReport boundary = rig.Run(input);
    REQUIRE(boundary.Phase == ContactPhase::Planted);
    REQUIRE(boundary.Result == SolveResult::Unreachable);
    REQUIRE(math::Abs(boundary.PositionError - SLACK) < ERROR_LIMIT);
    ++query.Tick;
    query.PlatformToWorld.Translation = Y * (0.5F + 2 * SLACK);
    REQUIRE(rig.Run(input).Phase == ContactPhase::Free);
}

TEST_CASE("Contact releases an unreachable ankle, replants and resets across a teleport", "[animation][modifiers]")
{
    Rig rig;
    rig.Prepare({ .Id = 1, .Kind = ModifierKind::Contact, .Joints = LEFT, .Settings = { .OffsetLocal = X * 0.2F } });
    ModifierInput input{};
    ContactQuery& query = input.Query;
    query = { .HasHit = true, .Tick = 1, .PointWorld = {-0.25F, -1.8F, 0}, .Window = 1 };
    REQUIRE(rig.Run(input).Phase == ContactPhase::Planted);
    ++query.Tick;
    query.PlatformToWorld.Translation = -Y * 0.2F;
    REQUIRE(rig.Run(input).Phase == ContactPhase::Free);
    ++query.Tick;
    query.PointWorld = Vector3{0, -1.7F, 0};
    REQUIRE(Length(rig.Run(input).AnchorWorld - query.PointWorld) < ERROR_LIMIT);
    query.Tick = 1;
    rig.Tick.Tick = 0;
    rig.Tick.ShouldReset = true;
    rig.Tick.ComponentToWorld = { .Translation = X * 10, .Rotation = MakeRotation(Y, QUARTER_TURN) };
    query.PointWorld = X * 10 - Y * 1.6F;
    REQUIRE(rig.Run(input).Phase == ContactPhase::Planted);
    const Vector3 soleComponent = TransformPoint(rig.Component.GetJoints()[3], X * 0.2F);
    REQUIRE(Length(Rotate(rig.Tick.ComponentToWorld.Rotation, soleComponent) + X * 10 - query.PointWorld) <
            ERROR_LIMIT);
}

AnimationStatus AdjustPelvis(GameModifierContext context) noexcept
{
    context.Joints[0].Local.Translation.Y += context.Input.TargetWorld.Translation.Y;
    return AnimationStatus::Success;
}

AnimationStatus RecordTip(GameModifierContext context) noexcept
{
    ++context.State[0];
    context.Scratch[0] = context.State[0];
    context.Curves[0] = context.Joints[0].Component.Translation.Y + static_cast<float32>(context.Scratch[0]);
    if (context.Input.Weight == 0)
    {
        context.Joints[0].Local.Translation.X = 1;
    }
    return AnimationStatus::Success;
}

TEST_CASE("Game slots enforce dependencies, read-only joints, schema and transactional state", "[animation][modifiers]")
{
    Rig rig;
    ModifierSlot pelvis{0, true};
    const ModifierSlot tip{3, false};
    const ModifierSlot curve{0, true};
    StaticArray<PoseModifier, 2> program{{
        { .Id = 1, .Stage = ModifierStage::BeforeConstraints, .Joints = {&pelvis, 1}, .FunctionOrNull = AdjustPelvis },
        {
            .Id = 2,
            .Stage = ModifierStage::AfterConstraints,
            .Joints = {&tip, 1},
            .Curves = {&curve, 1},
            .Schema = 7,
            .FunctionOrNull = RecordTip,
            .StateBytes = 1,
            .ScratchBytes = 1,
            .ShouldReadComponent = true,
        },
    }};
    ModifierPipeline& pipeline = rig.Pipeline;
    REQUIRE(pipeline.TryPrepare(rig.Bones, program, 1) == AnimationStatus::Success);
    pelvis.Index = 99;
    REQUIRE(pipeline.TryPrepare(rig.Bones, program, 1) == AnimationStatus::InvalidArgument);
    StaticArray<ModifierInput, 2> inputs{};
    inputs[0].TargetWorld.Translation.Y = 0.25F;
    const float32 value = 0;
    const auto stage = [&]() { return pipeline.TryStage(rig.Bones, rig.Authored, rig.Tick, inputs, {&value, 1}); };
    REQUIRE(stage() == AnimationStatus::InvalidArgument);
    inputs[1].Schema = 7;
    REQUIRE(stage() == AnimationStatus::Success);
    REQUIRE(pipeline.Commit() == true);
    REQUIRE(pipeline.GetCurves()[0] == -0.75F);
    REQUIRE(stage() == AnimationStatus::InvalidArgument);
    ++rig.Tick.Tick;
    REQUIRE(stage() == AnimationStatus::Success);
    inputs[1].Weight = 0;
    REQUIRE(stage() == AnimationStatus::InvalidArgument);
    REQUIRE(pipeline.Commit() == false);
    REQUIRE(pipeline.GetCurves()[0] == -0.75F);
    inputs[1].Weight = 1;
    inputs[0].TargetWorld.Translation.Y = std::numeric_limits<float32>::infinity();
    REQUIRE(stage() == AnimationStatus::InvalidTransform);
    inputs[0].TargetWorld.Translation.Y = 0.5F;
    REQUIRE(stage() == AnimationStatus::Success);
    REQUIRE(pipeline.Commit() == true);
    REQUIRE(pipeline.GetCurves()[0] == 0.5F);
    rig.Tick.ShouldReset = true;
    REQUIRE(stage() == AnimationStatus::Success);
    REQUIRE(pipeline.Commit() == true);
    REQUIRE(pipeline.GetCurves()[0] == -0.5F);
}

TEST_CASE("Curve writes and execution order must be declared before staging", "[animation][modifiers]")
{
    Rig rig;
    const ModifierSlot read{0, false};
    const ModifierSlot write{0, true};
    StaticArray<PoseModifier, 2> program{{
        {
            .Id = 1,
            .Joints = {&read, 1},
            .Curves = {&write, 1},
            .FunctionOrNull = RecordTip,
            .StateBytes = 1,
            .ScratchBytes = 1,
        },
        {
            .Id = 2,
            .Joints = {&read, 1},
            .Curves = {&write, 1},
            .FunctionOrNull = RecordTip,
            .StateBytes = 1,
            .ScratchBytes = 1,
        },
    }};
    REQUIRE(rig.Pipeline.TryPrepare(rig.Bones, program, 1) == AnimationStatus::InvalidArgument);
    program[1].Overlap = SharedWrite::Ordered;
    program[1].Stage = ModifierStage::BeforeConstraints;
    REQUIRE(rig.Pipeline.TryPrepare(rig.Bones, program, 1) == AnimationStatus::InvalidArgument);
    program[1].Stage = ModifierStage::AfterConstraints;
    REQUIRE(rig.Pipeline.TryPrepare(rig.Bones, program, 1) == AnimationStatus::Success);
    const StaticArray<ModifierInput, 2> inputs{};
    const float32 initial = 0;
    REQUIRE(rig.Pipeline.TryStage(rig.Bones, rig.Authored, rig.Tick, inputs, {&initial, 1}) ==
            AnimationStatus::Success);
    REQUIRE(rig.Pipeline.GetCandidateCurves()[0] == 1);
    REQUIRE(rig.Pipeline.GetCurves().IsEmpty() == true);
    REQUIRE(rig.Pipeline.Commit() == true);
    REQUIRE(rig.Pipeline.GetCandidateJoints().IsEmpty() == true);
    program[0].Curves = {&read, 1};
    REQUIRE(rig.Pipeline.TryPrepare(rig.Bones, program, 1) == AnimationStatus::Success);
    REQUIRE(rig.Pipeline.TryStage(rig.Bones, rig.Authored, rig.Tick, inputs, {&initial, 1}) ==
            AnimationStatus::InvalidArgument);
    REQUIRE(rig.Pipeline.GetCandidateCurves().IsEmpty() == true);
    REQUIRE(rig.Pipeline.Commit() == false);
}

// Thanks to the EG '07 tutorial "Inverse Kinematics and Kinetics for Virtual Humanoids"
// (doi:10.2312/egt.20071063), prioritized goals. Here the lower goal yields its full chain.
TEST_CASE("Shared reach yields to the planted chain through extension and recovery", "[animation][modifiers]")
{
    Rig rig;
    StaticArray<PoseModifier, 2> program{{
        { .Id = 1, .Kind = ModifierKind::Contact, .Joints = LEFT },
        { .Id = 2, .Kind = ModifierKind::TwoBone, .Joints = LEFT },
    }};
    REQUIRE(rig.Pipeline.TryPrepare(rig.Bones, program) == AnimationStatus::InvalidArgument);
    program[1].Overlap = SharedWrite::Yield;
    REQUIRE(rig.Pipeline.TryPrepare(rig.Bones, program) == AnimationStatus::Success);
    const Vector3 anchor{-0.25F, -1.99F, 0};
    StaticArray<ModifierInput, 2> inputs{};
    inputs[0].Query = { .HasHit = true, .PointWorld = anchor, .Window = 1 };
    for (int repeat = 0; repeat < 2; ++repeat)
    {
        for (const float32 excess : {0.0F, 0.005F, 0.02F, 0.1F, 0.02F, 0.005F, 0.0F})
        {
            inputs[0].Query.Tick = ++rig.Tick.Tick;
            inputs[1].TargetWorld.Translation = anchor - Y * excess;
            REQUIRE(rig.Pipeline.TryStage(rig.Bones, rig.Authored, rig.Tick, inputs) == AnimationStatus::Success);
            REQUIRE(rig.Pipeline.Commit() == true);
            REQUIRE(TryEvaluateComponentPose(rig.Bones, *rig.Pipeline.GetPoseOrNull(), rig.Component) ==
                    AnimationStatus::Success);
            REQUIRE(Length(rig.Component.GetJoints()[3].Translation - anchor) < ERROR_LIMIT);
            const ModifierReport report = rig.Pipeline.GetReports()[1];
            REQUIRE(math::Abs(report.PositionError - excess) < ERROR_LIMIT);
            REQUIRE(report.Result == (excess > 0.01F ? SolveResult::Unreachable
                                      : excess > 0   ? SolveResult::Limited
                                                     : SolveResult::Reached));
        }
    }
}

// Thanks to Girard and Maciejewski, "Computational Modeling for the Computer Animation of
// Legged Figures", SIGGRAPH '85, pp. 263–270, and Girard, "Interactive Design of 3-D
// Computer-Animated Legged Animal Motion", I3D '86, pp. 131–150, for the separate
// support/transfer phases and marker-aligned transition test described in #1180.
TEST_CASE("Fixed game ticks plant both feet through a synchronized turn at two presentation rates",
          "[animation][modifiers]")
{
    Rig rig;
    constexpr usize TICKS = 8;
    constexpr usize COUNT = 3;
    constexpr StaticArray<ModifierSlot, BONE_SLOTS> RIGHT{{{4, true}, {5, true}, {6, true}}};
    const ModifierSlot pelvis{0, true};
    const StaticArray<PoseModifier, COUNT> program{{
        { .Id = 1, .Stage = ModifierStage::BeforeConstraints, .Joints = {&pelvis, 1}, .FunctionOrNull = AdjustPelvis },
        { .Id = 2, .Kind = ModifierKind::Contact, .Joints = LEFT, .Settings = { .OffsetLocal = SOLE } },
        { .Id = 3, .Kind = ModifierKind::Contact, .Joints = RIGHT, .Settings = { .OffsetLocal = SOLE } },
    }};
    constexpr uint64 PLANT_LEFT = 11;
    constexpr uint64 PLANT_RIGHT = 12;
    constexpr uint64 RELEASE_LEFT = 13;
    constexpr uint64 RELEASE_RIGHT = 14;
    const uint64 track = 1;
    StaticArray<Clip, 2> clips;
    for (usize index = 0; index < 2; ++index)
    {
        const float64 duration = index == 0 ? 1 : 2;
        const StaticArray<ClipEventRecord, 4> markers{{
            { .EventId = PLANT_LEFT, .TimeSeconds = duration * 0.125 },
            { .EventId = PLANT_RIGHT, .TimeSeconds = duration * 0.5 },
            { .EventId = RELEASE_LEFT, .TimeSeconds = duration * 0.625 },
            { .EventId = RELEASE_RIGHT, .TimeSeconds = duration * 0.875 },
        }};
        const StaticArray<math::TransformTRS, 2> samples{{
            {},
            { .Translation = {0, index == 0 ? 0.05F : 0.1F, 0}, .Rotation = MakeRotation(Y, 0.4F) },
        }};
        clips[index] = PrepareClip(
            {
                .Identity = {index + 1, 1},
                .DurationSeconds = duration,
                .SampleRateHertz = 1 / duration,
                .SampleCount = 2,
                .TrackJointIds = {&track, 1},
                .Samples = samples,
                .Events = markers,
            },
            rig.Bones);
    }
    // Enter after two ticks at phase 1/4. The destination advances twice as fast through its two-second clip.
    const StaticArray<PosePlayer, 2> players{{{ .Id = 1 }, { .Id = 2, .StartSeconds = 0.5, .Rate = 2 }}};
    const PoseLayer walk{ .Id = 1, .PlayerId = 1 };
    const PoseLayer turn{ .Id = 2, .PlayerId = 2 };
    const StaticArray<PoseState, 2> states{{{ .Id = 1, .Layers = {&walk, 1} }, { .Id = 2, .Layers = {&turn, 1} }}};
    const PoseTransition edge{ .Id = 1, .FromId = 1, .ToId = 2, .DurationSeconds = 0.375 };
    const PoseProgram planProgram
    {
        .Players = players,
        .States = states,
        .Transitions = {&edge, 1},
        .InitialId = 1,
        .InputCount = 1,
    };
    StaticArray<StaticArray<Vector3, 2>, TICKS> reference{};
    const StaticArray<Vector3, 2> anchors{{{-0.25F, -1.65F, 0}, {0.25F, -1.65F, 0.15F}}};
    for (const usize cadence : {1U, 3U})
    {
        PosePlan plan;
        PoseDiagnostic diagnostic;
        REQUIRE(plan.TryCompile(rig.Bones, clips, planProgram, diagnostic) == AnimationStatus::Success);
        REQUIRE(rig.Pipeline.TryPrepare(rig.Bones, program) == AnimationStatus::Success);
        StaticArray<ModifierInput, COUNT> inputs{};
        inputs[0].TargetWorld.Translation.Y = 0.025F;
        ComponentPose presentation;
        REQUIRE(TryPrepareComponentPose(rig.Bones, presentation) == AnimationStatus::Success);
        usize deliveries = 0;
        for (usize tick = 1; tick <= TICKS; ++tick)
        {
            const bool shouldTurn = tick >= 3;
            REQUIRE(plan.TryStage(clips, {&shouldTurn, 1}, static_cast<float64>(STEP)) == AnimationStatus::Success);
            REQUIRE(plan.Commit() == true);
            const PoseTrace trace = plan.GetTrace();
            REQUIRE(trace.TransitionId == (tick == 3 ? 1 : 0));
            REQUIRE(trace.Players[shouldTurn == true ? 1 : 0].GetTimeSeconds() ==
                    static_cast<float64>(tick) * (shouldTurn == true ? 0.25 : 0.125));
            if (tick == 3 || tick == 4)
            {
                REQUIRE(trace.DestinationWeight > 0);
                REQUIRE(trace.DestinationWeight < 1);
            }
            for (const ClipEvent& event : trace.Events)
            {
                ++deliveries;
                const bool isLeft = event.EventId == PLANT_LEFT || event.EventId == RELEASE_LEFT;
                inputs[isLeft == true ? 1 : 2].Query.Window =
                    event.EventId == PLANT_LEFT || event.EventId == PLANT_RIGHT ? 1 : 0;
            }
            for (usize side = 0; side < 2; ++side)
            {
                ContactQuery& query = inputs[side + 1].Query;
                query.Tick = tick;
                query.HasHit = true;
                const bool isCapture = tick == (side == 0 ? 1 : 4);
                query.PointWorld = isCapture == true ? anchors[side] : anchors[side] + Z * 0.1F;
            }
            rig.Tick.Tick = tick;
            rig.Tick.ComponentToWorld.Translation = X * (0.01F * static_cast<float32>(tick));
            REQUIRE(rig.Pipeline.TryStage(rig.Bones, *plan.GetPoseOrNull(), rig.Tick, inputs) ==
                    AnimationStatus::Success);
            REQUIRE(rig.Pipeline.Commit() == true);
            const LocalPose& pose = *rig.Pipeline.GetPoseOrNull();
            REQUIRE(TryEvaluateComponentPose(rig.Bones, pose, rig.Component) == AnimationStatus::Success);
            if (tick % cadence == 0)
            {
                REQUIRE(TryEvaluateComponentPose(rig.Bones, pose, presentation) == AnimationStatus::Success);
                REQUIRE(presentation.GetSourceRevision() == pose.GetRevision());
            }
            for (usize side = 0; side < 2; ++side)
            {
                const bool isPlanted = side == 0 ? tick <= 4 : tick >= 4 && tick <= 6;
                const ModifierReport report = rig.Pipeline.GetReports()[side + 1];
                REQUIRE(report.Phase == (isPlanted == true ? ContactPhase::Planted : ContactPhase::Free));
                const Vector3 point = TransformPoint(rig.Component.GetJoints()[side == 0 ? 3 : 6], SOLE) +
                                      rig.Tick.ComponentToWorld.Translation;
                if (isPlanted == true)
                {
                    REQUIRE(Length(point - anchors[side]) < ERROR_LIMIT);
                    REQUIRE(Length(report.AnchorWorld - anchors[side]) < ERROR_LIMIT);
                }
                if (tick > 1)
                {
                    const float32 displacement = Length(point - reference[tick - 2][side]);
                    REQUIRE(displacement < 0.6F);
                    if (tick == (side == 0 ? 5 : 7))
                    {
                        REQUIRE(displacement > 0.25F);
                    }
                }
                if (cadence == 1)
                {
                    reference[tick - 1][side] = point;
                }
                REQUIRE(point == reference[tick - 1][side]);
            }
        }
        REQUIRE(deliveries == 4);
    }
}
} // namespace
