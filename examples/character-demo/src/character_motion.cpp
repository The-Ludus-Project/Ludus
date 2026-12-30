#include "character_motion.h"

#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/quaternion.hpp>

#include <cmath>
#include <cstring>

// Order of evaluation: locomotion plan, motor, recoil, foot contacts, then the support hand. The secondary hand follows
// the tool that the primary hand carries, so it solves in its own pipeline after the primary arm is final. Design:
// docs/architecture/skeletal-animation.md, "Foot and hand contacts" and the layering table.
namespace ludus::character_demo
{
namespace
{
using animation::AnimationStatus;
using animation::RootTransform;
using foundation::BorrowedView;
using foundation::StaticArray;
using foundation::uint8;
namespace math = foundation::math;
constexpr foundation::logging::LogCategory MOTION_LOG{"CharacterMotion"};

// Persistent joint and socket IDs of tests/scenes/characters/neutral-human/rig.json.
constexpr uint64 CHEST_ID = 3;
constexpr uint64 LEFT_SHOULDER_ID = 6;
constexpr uint64 LEFT_ELBOW_ID = 7;
constexpr uint64 LEFT_WRIST_ID = 8;
constexpr uint64 RIGHT_SHOULDER_ID = 10;
constexpr uint64 RIGHT_ELBOW_ID = 11;
constexpr uint64 LEFT_HIP_ID = 14;
constexpr uint64 LEFT_KNEE_ID = 15;
constexpr uint64 LEFT_ANKLE_ID = 16;
constexpr uint64 RIGHT_HIP_ID = 18;
constexpr uint64 RIGHT_KNEE_ID = 19;
constexpr uint64 RIGHT_ANKLE_ID = 20;
constexpr uint64 LEFT_GRIP_ID = 104;
constexpr uint64 RIGHT_GRIP_ID = 105;
constexpr uint64 LEFT_SOLE_ID = 106;
constexpr uint64 RIGHT_SOLE_ID = 107;
/// Hip, knee and ankle, or shoulder, elbow and wrist.
constexpr usize LIMB_JOINTS = 3;

constexpr float64 FADE_SECONDS = 0.2;
constexpr float32 TURN_RADIANS_PER_SECOND = 1.6F;
/// A gait change waits until the walking or running cycle is this close after a foot strike, so both clips enter the
/// fade with the same foot forward.
constexpr float64 GAIT_PHASE_WINDOW = 0.09;
constexpr float64 HALF_CYCLE = 0.5;

/// Critically damped recoil spring.
constexpr float32 RECOIL_RATE = 22;
/// Impulse that displaces the spring by one at its peak, RECOIL_RATE * e.
constexpr float32 RECOIL_IMPULSE = RECOIL_RATE * 2.7182818F;
constexpr uint32 FIRE_COOLDOWN_TICKS = 18;
/// Bends in radians at a displacement of one: the chest leans back and the main arm folds towards the shoulder.
constexpr StaticArray<float32, LIMB_JOINTS> RECOIL_BENDS{{-0.05F, -0.18F, 0.24F}};
constexpr usize IMPULSE_CURVE = 0;
constexpr usize RECOIL_CURVE = 1;
constexpr usize CURVE_COUNT = 2;

constexpr float32 FOOT_SWING_LIMIT = 0.5F;
constexpr float32 FOOT_RAMP_SECONDS = 0.08F;
constexpr float32 FOOT_CAPTURE_SPEED = 0.7F;
constexpr float32 FOOT_REACH_SLACK = 0.02F;
constexpr usize RECOIL_MODIFIER = 0;
constexpr usize FIRST_FOOT_MODIFIER = 1;
constexpr usize BODY_MODIFIER_COUNT = FIRST_FOOT_MODIFIER + FOOT_COUNT;
/// The left elbow hangs below and outside the line from shoulder to grip.
constexpr math::Vector3 ELBOW_POLE{0.5F, -1, 0.1F};
constexpr uint64 FLOOR_ID = 1;

struct StateDefinition final
{
    Motion Gait = Motion::Idle;
    Motion Hold = Motion::Carry;
};
constexpr StaticArray<StateDefinition, STATE_COUNT> STATES{{
    {Motion::Idle, Motion::Carry},
    {Motion::Walk, Motion::Carry},
    {Motion::Run, Motion::Carry},
    {Motion::RunLate, Motion::Carry},
    {Motion::Idle, Motion::Aim},
    {Motion::Walk, Motion::Aim},
}};

template <typename Enum>
constexpr usize ToIndex(Enum value) noexcept
{
    return static_cast<usize>(value);
}
/// Plan records use one-based identities because zero means none.
constexpr uint64 ToId(usize index) noexcept
{
    return uint64{index} + 1;
}
math::Affine3 ToAffine(const RootTransform& value) noexcept
{
    return math::ToAffine3({ .Translation = value.Translation, .Rotation = value.Rotation });
}
RootTransform Compose(const RootTransform& left, const RootTransform& right) noexcept
{
    RootTransform composed;
    if (animation::TryComposeRootTransforms(left, right, composed) != AnimationStatus::Success)
    {
        return left;
    }
    return composed;
}
math::Quaternion MakeRotation(math::Vector3 axis, float32 radians) noexcept
{
    math::Quaternion rotation;
    if (math::TryFromAxisAngle(axis, radians, rotation) != math::MathStatus::Success)
    {
        return math::QuaternionIdentity();
    }
    return rotation;
}

/// Exact step of the critically damped spring, then one bend per declared joint.
AnimationStatus ApplyRecoil(animation::GameModifierContext context) noexcept
{
    StaticArray<float32, 2> state{};
    std::memcpy(state.GetData(), context.State.begin(), sizeof(state));
    const float32 velocity = state[1] + context.Curves[IMPULSE_CURVE];
    const float32 slope = velocity + RECOIL_RATE * state[0];
    const float32 decay = std::exp(-RECOIL_RATE * context.Tick.Seconds);
    const float32 displacement = (state[0] + slope * context.Tick.Seconds) * decay;
    state[1] = (velocity - RECOIL_RATE * slope * context.Tick.Seconds) * decay;
    state[0] = displacement;
    std::memcpy(context.State.begin(), state.GetData(), sizeof(state));
    context.Curves[RECOIL_CURVE] = displacement;
    for (usize i = 0; i < RECOIL_BENDS.GetSize(); ++i)
    {
        math::Quaternion& rotation = context.Joints[i].Local.Rotation;
        if (math::TryNormalize(rotation * MakeRotation({1, 0, 0}, RECOIL_BENDS[i] * displacement), rotation) !=
            math::MathStatus::Success)
        {
            return AnimationStatus::InvalidTransform;
        }
    }
    return AnimationStatus::Success;
}
bool IsSuccess(AnimationStatus status, std::string_view step) noexcept
{
    if (status == AnimationStatus::Success)
    {
        return true;
    }
    LUDUS_LOG_ERROR(MOTION_LOG, "{} failed with animation status {}.", step, static_cast<uint32>(status));
    return false;
}
const content::procedural::HumanSocket* FindSocketOrNull(const content::procedural::HumanRig& rig,
                                                         uint64 socketId) noexcept
{
    for (const content::procedural::HumanSocket& socket : rig.Sockets)
    {
        if (socket.SocketId == socketId)
        {
            return &socket;
        }
    }
    LUDUS_LOG_ERROR(MOTION_LOG, "The rig has no socket {}. Use the neutral-human rig.", socketId);
    return nullptr;
}
} // namespace

uint32 CharacterMotion::findJoint(uint64 jointId) const noexcept
{
    uint32 index = 0;
    const AnimationStatus status = mAssets.Rig.Skeleton.TryFindJointIndex(jointId, index);
    LUDUS_REQUIRE(status == AnimationStatus::Success, "The neutral-human rig owns every joint the demo names");
    return index;
}

RootTransform CharacterMotion::getJointFrame(const animation::LocalPose& pose, uint32 joint) const noexcept
{
    const BorrowedView<const animation::SkeletonJointRecord> records = mAssets.Rig.Skeleton.GetJoints();
    const BorrowedView<const math::TransformTRS> locals = pose.GetJoints();
    RootTransform frame{locals[joint].Translation, locals[joint].Rotation};
    for (uint32 parent = records[joint].ParentIndex; parent != animation::NO_PARENT_JOINT;
         parent = records[parent].ParentIndex)
    {
        frame = Compose({locals[parent].Translation, locals[parent].Rotation}, frame);
    }
    return frame;
}

bool CharacterMotion::TryPrepare(CharacterAssets&& other) noexcept
{
    mAssets = foundation::Move(other);
    if (preparePlan() == false || prepareConstraints() == false || prepareTool() == false ||
        IsSuccess(animation::TryPrepareComponentPose(mAssets.Rig.Skeleton, mAuthored), "Pose preparation") == false ||
        IsSuccess(animation::TryPrepareComponentPose(mAssets.Rig.Skeleton, mPosed), "Pose preparation") == false)
    {
        return false;
    }
    for (usize level = 0; level < mAssets.Rig.Levels.GetSize(); ++level)
    {
        if (mPalettes[level].TryResize(mAssets.Rig.Levels[level].Binding.GetPaletteSize()) == false)
        {
            return false;
        }
    }
    // One tick gives presentation a pose before the first frame.
    return TryTick({});
}

bool CharacterMotion::preparePlan() noexcept
{
    const animation::PoseMaskEntry upperBody{ .JointId = CHEST_ID, .ShouldIncludeDescendants = true };
    StaticArray<animation::PosePlayer, MOTION_COUNT> players{};
    for (usize i = 0; i < MOTION_COUNT; ++i)
    {
        players[i].Id = ToId(i);
    }
    players[ToIndex(Motion::RunLate)].StartSeconds =
        mAssets.Clips[ToIndex(Motion::RunLate)].GetDurationSeconds() * HALF_CYCLE;
    StaticArray<StaticArray<animation::PoseLayer, 2>, STATE_COUNT> layers{};
    StaticArray<animation::PoseState, STATE_COUNT> states{};
    StaticArray<animation::PoseTransition, STATE_COUNT*(STATE_COUNT - 1)> transitions{};
    usize transitionCount = 0;
    for (usize i = 0; i < STATE_COUNT; ++i)
    {
        layers[i][0] = { .Id = ToId(i * 2), .PlayerId = ToId(ToIndex(STATES[i].Gait)) };
        layers[i][1] =
        {
            .Id = ToId(i * 2 + 1),
            .PlayerId = ToId(ToIndex(STATES[i].Hold)),
            .Operation = animation::PoseOperation::Override,
            .Mask = {&upperBody, 1},
        };
        // The motor owns movement, so no state names a root player.
        states[i] = { .Id = ToId(i), .Layers = {layers[i].GetData(), layers[i].GetSize()} };
        for (usize target = 0; target < STATE_COUNT; ++target)
        {
            if (target != i)
            {
                transitions[transitionCount] =
                {
                    .Id = ToId(transitionCount),
                    .FromId = ToId(i),
                    .ToId = ToId(target),
                    .InputIndex = target,
                    .DurationSeconds = FADE_SECONDS,
                };
                ++transitionCount;
            }
        }
    }
    animation::PoseDiagnostic diagnostic;
    const AnimationStatus status = mPlan.TryCompile(mAssets.Rig.Skeleton,
                                                    {mAssets.Clips.GetData(), mAssets.Clips.GetSize()},
                                                    {
                                                        .Players = {players.GetData(), players.GetSize()},
                                                        .States = {states.GetData(), states.GetSize()},
                                                        .Transitions = {transitions.GetData(), transitionCount},
                                                        .InitialId = ToId(ToIndex(CharacterState::IdleCarry)),
                                                        .InputCount = STATE_COUNT,
                                                    },
                                                    diagnostic);
    if (status != AnimationStatus::Success)
    {
        LUDUS_LOG_ERROR(MOTION_LOG,
                        "The pose plan was rejected at record {} (field {}).",
                        diagnostic.Id,
                        static_cast<uint32>(diagnostic.Field));
    }
    return status == AnimationStatus::Success;
}

bool CharacterMotion::prepareConstraints() noexcept
{
    const animation::Skeleton& skeleton = mAssets.Rig.Skeleton;
    animation::LocalPose rest;
    if (IsSuccess(animation::TryPrepareLocalPose(skeleton, rest), "Rest pose") == false)
    {
        return false;
    }
    constexpr StaticArray<StaticArray<uint64, LIMB_JOINTS>, FOOT_COUNT> LEGS{{
        {{LEFT_HIP_ID, LEFT_KNEE_ID, LEFT_ANKLE_ID}},
        {{RIGHT_HIP_ID, RIGHT_KNEE_ID, RIGHT_ANKLE_ID}},
    }};
    constexpr StaticArray<uint64, FOOT_COUNT> SOLES{{LEFT_SOLE_ID, RIGHT_SOLE_ID}};
    StaticArray<animation::PoseModifier, BODY_MODIFIER_COUNT> program{};
    const StaticArray<animation::ModifierSlot, LIMB_JOINTS> recoilJoints{{
        {findJoint(CHEST_ID), true},
        {findJoint(RIGHT_SHOULDER_ID), true},
        {findJoint(RIGHT_ELBOW_ID), true},
    }};
    constexpr StaticArray<animation::ModifierSlot, CURVE_COUNT> RECOIL_CURVES{{
        {IMPULSE_CURVE, false},
        {RECOIL_CURVE, true},
    }};
    program[RECOIL_MODIFIER] =
    {
        .Id = ToId(RECOIL_MODIFIER),
        .Stage = animation::ModifierStage::BeforeConstraints,
        .Joints = {recoilJoints.GetData(), recoilJoints.GetSize()},
        .Curves = {RECOIL_CURVES.GetData(), RECOIL_CURVES.GetSize()},
        .FunctionOrNull = ApplyRecoil,
        .StateBytes = sizeof(float32) * 2,
    };
    StaticArray<StaticArray<animation::ModifierSlot, LIMB_JOINTS>, FOOT_COUNT> legSlots{};
    for (usize i = 0; i < FOOT_COUNT; ++i)
    {
        Foot& foot = mFeet[i];
        for (usize joint = 0; joint < LIMB_JOINTS; ++joint)
        {
            foot.Joints[joint] = findJoint(LEGS[i][joint]);
            legSlots[i][joint] = {foot.Joints[joint], true};
        }
        const content::procedural::HumanSocket* soleOrNull = FindSocketOrNull(mAssets.Rig, SOLES[i]);
        if (soleOrNull == nullptr)
        {
            return false;
        }
        foot.SoleJoint = soleOrNull->Joint;
        foot.SoleSocketId = soleOrNull->SocketId;
        foot.SoleLocal = soleOrNull->Local.Translation;
        const RootTransform ankle = getJointFrame(rest, foot.Joints[2]);
        const RootTransform sole = Compose(getJointFrame(rest, foot.SoleJoint), {foot.SoleLocal, {}});
        const math::Quaternion toAnkle = math::Conjugate(ankle.Rotation);
        animation::PoseModifier& contact = program[FIRST_FOOT_MODIFIER + i];
        contact.Id = ToId(FIRST_FOOT_MODIFIER + i);
        contact.Kind = animation::ModifierKind::Contact;
        contact.Joints = {legSlots[i].GetData(), legSlots[i].GetSize()};
        contact.Settings.UpLocal = math::Rotate(toAnkle, {0, 1, 0});
        contact.Settings.OffsetLocal = math::Rotate(toAnkle, sole.Translation - ankle.Translation);
        contact.Settings.SwingLimit = FOOT_SWING_LIMIT;
        contact.Settings.RampSeconds = FOOT_RAMP_SECONDS;
        contact.Settings.CaptureSpeed = FOOT_CAPTURE_SPEED;
        contact.Settings.ReachSlack = FOOT_REACH_SLACK;
    }
    constexpr StaticArray<uint64, LIMB_JOINTS> ARM{{LEFT_SHOULDER_ID, LEFT_ELBOW_ID, LEFT_WRIST_ID}};
    StaticArray<animation::ModifierSlot, LIMB_JOINTS> armSlots{};
    for (usize joint = 0; joint < LIMB_JOINTS; ++joint)
    {
        mSupportArm[joint] = findJoint(ARM[joint]);
        armSlots[joint] = {mSupportArm[joint], true};
    }
    animation::PoseModifier support;
    support.Id = 1;
    support.Kind = animation::ModifierKind::TwoBone;
    support.Joints = {armSlots.GetData(), armSlots.GetSize()};
    support.Settings.ShouldOrientTip = true;
    return IsSuccess(mBody.TryPrepare(skeleton, {program.GetData(), program.GetSize()}, CURVE_COUNT),
                     "Recoil and foot program") == true &&
           IsSuccess(mSupport.TryPrepare(skeleton, {&support, 1}), "Support hand program") == true;
}

bool CharacterMotion::prepareTool() noexcept
{
    const content::procedural::HumanSocket* mainOrNull = FindSocketOrNull(mAssets.Rig, RIGHT_GRIP_ID);
    const content::procedural::HumanSocket* supportOrNull = FindSocketOrNull(mAssets.Rig, LEFT_GRIP_ID);
    animation::LocalPose aim;
    if (mainOrNull == nullptr || supportOrNull == nullptr ||
        IsSuccess(animation::TryPrepareLocalPose(mAssets.Rig.Skeleton, aim), "Aim pose") == false ||
        IsSuccess(animation::TrySampleClip(mAssets.Clips[ToIndex(Motion::Aim)], 0, aim), "Aim sample") == false)
    {
        return false;
    }
    mMainHand = mainOrNull->Joint;
    mSupportHand = supportOrNull->Joint;
    mSupportGrip = supportOrNull->Local.Translation;
    // The authored aim points the tool along the character's forward axis; both hands keep that attitude.
    const RootTransform mainHand = getJointFrame(aim, mMainHand);
    mToolInHand = {mainOrNull->Local.Translation, math::Conjugate(mainHand.Rotation)};
    const RootTransform supportWrist = getJointFrame(aim, mSupportArm[2]);
    const RootTransform gripInWrist = Compose(animation::InvertRootTransform(supportWrist),
                                              Compose(getJointFrame(aim, mSupportHand), {mSupportGrip, {}}));
    mSupportInTool.Rotation = supportWrist.Rotation;
    mSupportInTool.Translation =
        math::Vector3{0, 0, TOOL_FORE_GRIP_METRES} - math::Rotate(supportWrist.Rotation, gripInWrist.Translation);
    return true;
}

float64 CharacterMotion::getGaitTime(CharacterState state) const noexcept
{
    return mPlan.GetTrace().Players[ToIndex(STATES[ToIndex(state)].Gait)].GetTimeSeconds();
}

float32 CharacterMotion::getGaitSpeed(CharacterState state) const noexcept
{
    const animation::Clip& clip = mAssets.Clips[ToIndex(STATES[ToIndex(state)].Gait)];
    return clip.GetRootEnd().Translation.Z / static_cast<float32>(clip.GetDurationSeconds());
}

bool CharacterMotion::selectTarget(const CharacterInput& input, CharacterState& outTarget) const noexcept
{
    const CharacterState current = mReport.State;
    const Motion gait = STATES[ToIndex(current)].Gait;
    const bool isRunning = gait == Motion::Run || gait == Motion::RunLate;
    const float64 phase = getGaitTime(current) / mAssets.Clips[ToIndex(gait)].GetDurationSeconds();
    if (input.IsMoving == false)
    {
        outTarget = input.ShouldAim == true ? CharacterState::IdleAim : CharacterState::IdleCarry;
    }
    else if (input.ShouldRun == true && input.ShouldAim == false)
    {
        if (isRunning == true)
        {
            return false;
        }
        const bool isSecondStrike = phase >= HALF_CYCLE && phase < HALF_CYCLE + GAIT_PHASE_WINDOW;
        if (gait == Motion::Walk && phase >= GAIT_PHASE_WINDOW && isSecondStrike == false)
        {
            return false;
        }
        outTarget =
            gait == Motion::Walk && isSecondStrike == true ? CharacterState::RunLateCarry : CharacterState::RunCarry;
    }
    else
    {
        if (isRunning == true && phase >= GAIT_PHASE_WINDOW)
        {
            return false;
        }
        outTarget = input.ShouldAim == true ? CharacterState::WalkAim : CharacterState::WalkCarry;
    }
    return outTarget != current;
}

void CharacterMotion::advanceMotor(const CharacterInput& input) noexcept
{
    const animation::PoseTrace trace = mPlan.GetTrace();
    if (trace.TransitionId != 0)
    {
        mFadeSpeed = mReport.Speed;
        mReport.State = static_cast<CharacterState>(trace.Path[trace.Path.GetSize() - 1] - 1);
    }
    mReport.StateWeight = trace.DestinationWeight;
    // Movement follows the same ramp as the pose blend, which keeps the blended stride near the ground speed.
    mReport.Speed = mFadeSpeed + (getGaitSpeed(mReport.State) - mFadeSpeed) * trace.DestinationWeight;
    constexpr float32 SECONDS = static_cast<float32>(TICK_SECONDS);
    mHeading += math::Clamp(input.Turn, -1.0F, 1.0F) * TURN_RADIANS_PER_SECOND * SECONDS;
    mActor.Rotation = MakeRotation({0, 1, 0}, mHeading);
    mActor.Translation = mActor.Translation + math::Rotate(mActor.Rotation, {0, 0, 1}) * (mReport.Speed * SECONDS);
}

math::Vector3 CharacterMotion::getSoleWorld(const Foot& foot, const animation::ComponentPose& pose) const noexcept
{
    return math::TransformPoint(math::Compose(ToAffine(mActor), pose.GetJoints()[foot.SoleJoint]), foot.SoleLocal);
}

bool CharacterMotion::solveBody(bool shouldPulse) noexcept
{
    const animation::LocalPose& authored = *mPlan.GetPoseOrNull();
    if (IsSuccess(animation::TryEvaluateComponentPose(mAssets.Rig.Skeleton, authored, mAuthored), "Authored pose") ==
        false)
    {
        return false;
    }
    const usize gait = ToIndex(STATES[ToIndex(mReport.State)].Gait);
    const float64 gaitSeconds = getGaitTime(mReport.State);
    StaticArray<animation::ModifierInput, BODY_MODIFIER_COUNT> inputs{};
    for (usize i = 0; i < FOOT_COUNT; ++i)
    {
        Foot& foot = mFeet[i];
        const math::Vector3 sole = getSoleWorld(foot, mAuthored);
        const math::Vector3 previous = mReport.Tick == 1 ? sole : foot.AuthoredWorld;
        foot.AuthoredWorld = sole;
        bool isSupporting = false;
        for (const content::procedural::HumanContact& contact : mAssets.Contacts[gait])
        {
            isSupporting =
                isSupporting == true || (contact.SocketId == foot.SoleSocketId && gaitSeconds >= contact.BeginSeconds &&
                                         gaitSeconds < contact.EndSeconds);
        }
        // A leg that could not hold its anchor last tick lets go, instead of dragging a planted foot.
        isSupporting = isSupporting == true && mReport.Feet[i].Result != animation::SolveResult::Unreachable;
        animation::ModifierInput& input = inputs[FIRST_FOOT_MODIFIER + i];
        input.PoleWorld = math::Rotate(mActor.Rotation, {0, 0, 1});
        input.Query.HasHit = true;
        input.Query.Tick = mReport.Tick;
        input.Query.PlatformId = FLOOR_ID;
        input.Query.Generation = 1;
        input.Query.PointWorld = {sole.X, 0, sole.Z};
        input.Query.Window = isSupporting == true ? 1.0F : 0.0F;
        input.Query.RelativeSpeed = math::Length(sole - previous) / static_cast<float32>(TICK_SECONDS);
    }
    const animation::ModifierTick tick
    {
        .Tick = mReport.Tick,
        .Seconds = static_cast<float32>(TICK_SECONDS),
        .ComponentToWorld = mActor,
    };
    const StaticArray<float32, CURVE_COUNT> curves{{shouldPulse == true ? RECOIL_IMPULSE : 0.0F, 0}};
    if (IsSuccess(mBody.TryStage(mAssets.Rig.Skeleton,
                                 authored,
                                 tick,
                                 {inputs.GetData(), inputs.GetSize()},
                                 {curves.GetData(), curves.GetSize()}),
                  "Recoil and foot constraints") == false)
    {
        return false;
    }
    mReport.Recoil = mBody.GetCandidateCurves()[RECOIL_CURVE];
    return mBody.Commit();
}

bool CharacterMotion::solveSupportHand() noexcept
{
    const animation::LocalPose& body = *mBody.GetPoseOrNull();
    const RootTransform tool = Compose(Compose(mActor, getJointFrame(body, mMainHand)), mToolInHand);
    mToolToWorld = ToAffine(tool);
    const math::Vector3 foreGrip = math::TransformPoint(mToolToWorld, {0, 0, TOOL_FORE_GRIP_METRES});
    const RootTransform hand = Compose(mActor, getJointFrame(body, mSupportHand));
    mReport.SupportHandBefore = math::Length(hand.Translation + math::Rotate(hand.Rotation, mSupportGrip) - foreGrip);
    animation::ModifierInput input;
    input.TargetWorld = Compose(tool, mSupportInTool);
    input.PoleWorld = math::Rotate(mActor.Rotation, ELBOW_POLE);
    const animation::ModifierTick tick
    {
        .Tick = mReport.Tick,
        .Seconds = static_cast<float32>(TICK_SECONDS),
        .ComponentToWorld = mActor,
    };
    if (IsSuccess(mSupport.TryStage(mAssets.Rig.Skeleton, body, tick, {&input, 1}), "Support hand constraint") == false)
    {
        return false;
    }
    return mSupport.Commit();
}

bool CharacterMotion::publish() noexcept
{
    if (IsSuccess(animation::TryEvaluateComponentPose(mAssets.Rig.Skeleton, *mSupport.GetPoseOrNull(), mPosed),
                  "Final pose") == false)
    {
        return false;
    }
    mMeshToWorld = ToAffine(mActor);
    const math::Affine3 hand = math::Compose(mMeshToWorld, mPosed.GetJoints()[mSupportHand]);
    mReport.SupportHandError = math::Length(math::TransformPoint(hand, mSupportGrip) -
                                            math::TransformPoint(mToolToWorld, {0, 0, TOOL_FORE_GRIP_METRES}));
    const BorrowedView<const animation::ModifierReport> reports = mBody.GetReports();
    for (usize i = 0; i < FOOT_COUNT; ++i)
    {
        const animation::ModifierReport& contact = reports[FIRST_FOOT_MODIFIER + i];
        FootReport& report = mReport.Feet[i];
        report = { .Phase = contact.Phase, .Result = contact.Result, .Support = contact.Support };
        if (contact.Phase == animation::ContactPhase::Planted)
        {
            report.AnchorError = math::Length(getSoleWorld(mFeet[i], mPosed) - contact.AnchorWorld);
            const math::Vector3 slip = mFeet[i].AuthoredWorld - contact.AnchorWorld;
            report.AuthoredSlip = math::Length(math::Vector3{slip.X, 0, slip.Z});
        }
    }
    beginPresentation();
    return true;
}

animation::PoseTrace CharacterMotion::GetTrace() const noexcept
{
    return mPlan.GetTrace();
}

void CharacterMotion::beginPresentation() noexcept
{
    if (mHasPalette == false && mReport.Tick > 1)
    {
        mReport.LastSkippedTick = mReport.Tick - 1;
    }
    mHasPalette = false;
}

bool CharacterMotion::TryPresent() noexcept
{
    if (mReport.Tick == 0)
    {
        return false;
    }
    const animation::ComponentPose& pose = mIsEditing == true ? mSampler.GetPose() : mPosed;
    for (usize level = 0; level < mAssets.Rig.Levels.GetSize(); ++level)
    {
        if (IsSuccess(animation::TryComputeSkinningPalette(mAssets.Rig.Levels[level].Binding,
                                                           pose,
                                                           {mPalettes[level].GetData(), mPalettes[level].GetSize()}),
                      "Skinning palette") == false)
        {
            return false;
        }
    }
    mHasPalette = true;
    return true;
}

bool CharacterMotion::TryPlayEdit(const AnimationEdit& edit) noexcept
{
    if (mSampler.TryPrepare(mAssets) == false)
    {
        return false;
    }
    const EditResult result = mSampler.Configure(mAssets, edit);
    if (result.ErrorOrNull != nullptr)
    {
        LUDUS_LOG_ERROR(MOTION_LOG, "{} Wrist residual {} m.", result.ErrorOrNull, result.HandError);
        return false;
    }
    mHasProp = edit.IsWalking == true && edit.CarryWeight > 0;
    mEditTick = 0;
    EditSample sample;
    mIsEditing = true;
    if (TrySeekEdit(0, sample) == false)
    {
        mIsEditing = false;
    }
    return mIsEditing;
}

bool CharacterMotion::TrySeekEdit(float64 seconds, EditSample& outSample, bool shouldPresent) noexcept
{
    EditSample sample;
    if (mSampler.TrySample(mAssets, seconds, sample) == false)
    {
        return false;
    }
    ++mReport.Tick;
    beginPresentation();
    if (shouldPresent == true && TryPresent() == false)
    {
        return false;
    }
    mMeshToWorld = sample.MeshToWorld;
    // The scene has a fixed draw list. Park the tool below the floor on takes without a prop.
    constexpr float32 BELOW_FLOOR = -2;
    mToolToWorld = mHasProp == true ? sample.ToolToWorld : math::Affine3{ .Translation = {0, BELOW_FLOOR, 0} };
    outSample = sample;
    return true;
}

bool CharacterMotion::TryTick(const CharacterInput& input, bool shouldPresent) noexcept
{
    if (mIsEditing == true)
    {
        constexpr uint64 PERIOD = static_cast<uint64>(CLIP_SECONDS * TICK_RATE_HERTZ);
        mEditTick = (mEditTick + 1) % PERIOD;
        EditSample sample;
        return TrySeekEdit(static_cast<float64>(mEditTick) * TICK_SECONDS, sample, shouldPresent);
    }
    StaticArray<bool, STATE_COUNT> requests{};
    CharacterState target = mReport.State;
    if (selectTarget(input, target) == true)
    {
        requests[ToIndex(target)] = true;
    }
    if (IsSuccess(mPlan.TryStage({mAssets.Clips.GetData(), mAssets.Clips.GetSize()},
                                 {requests.GetData(), requests.GetSize()},
                                 TICK_SECONDS),
                  "Pose plan") == false ||
        mPlan.Commit() == false)
    {
        return false;
    }
    ++mReport.Tick;
    advanceMotor(input);
    const bool isAimReady = STATES[ToIndex(mReport.State)].Hold == Motion::Aim && mReport.StateWeight >= 1;
    const bool shouldPulse = input.ShouldFire == true && isAimReady == true && mCooldownTicks == 0;
    mCooldownTicks = shouldPulse == true ? FIRE_COOLDOWN_TICKS : mCooldownTicks - (mCooldownTicks > 0 ? 1 : 0);
    return solveBody(shouldPulse) == true && solveSupportHand() == true && publish() == true &&
           (shouldPresent == false || TryPresent() == true);
}

const content::procedural::HumanRig& CharacterMotion::GetRig() const noexcept
{
    return mAssets.Rig;
}
BorrowedView<const math::Affine3> CharacterMotion::GetPalette(usize level) const noexcept
{
    if (mHasPalette == false)
    {
        return {nullptr, 0};
    }
    return {mPalettes[level].GetData(), mPalettes[level].GetSize()};
}
BorrowedView<const math::Affine3> CharacterMotion::GetJoints() const noexcept
{
    return mIsEditing == true ? mSampler.GetPose().GetJoints() : mPosed.GetJoints();
}
const math::Affine3& CharacterMotion::GetMeshToWorld() const noexcept
{
    return mMeshToWorld;
}
const math::Affine3& CharacterMotion::GetToolToWorld() const noexcept
{
    return mToolToWorld;
}
float32 CharacterMotion::GetHeading() const noexcept
{
    return mHeading;
}
const CharacterReport& CharacterMotion::GetReport() const noexcept
{
    return mReport;
}
} // namespace ludus::character_demo
