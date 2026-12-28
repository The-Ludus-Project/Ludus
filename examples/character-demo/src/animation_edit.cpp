#include "animation_edit.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::character_demo
{
namespace
{
namespace math = foundation::math;
using animation::AnimationStatus;
using math::Vector3;
constexpr AnimationStatus OK = AnimationStatus::Success;
constexpr usize REACH = static_cast<usize>(Motion::Reach);
constexpr usize WALK = static_cast<usize>(Motion::Walk);
constexpr usize CARRY = static_cast<usize>(Motion::Carry);
constexpr uint64 CHEST = 3;
constexpr uint64 SHOULDER = 6;
constexpr uint64 ELBOW = 7;
constexpr uint64 WRIST = 8;
constexpr uint64 RIGHT_SOLE = 107;
constexpr usize CHAIN_LENGTH = 3;
constexpr float32 YAW_RADIANS = 0.42F;
constexpr Vector3 PLACEMENT{0.25F, 0, -0.12F};
constexpr float64 TURN_RATE = 1.25;
constexpr float32 FIXED_STEP = 1.0F / 60;
constexpr float32 MAX_CORRECTION_RADIANS = 1.2F;
constexpr uint64 RIGHT_GRIP = 105;
constexpr uint64 LEFT_GRIP = 104;

bool HasAncestor(const animation::Skeleton& skeleton, uint32 index, uint32 ancestor) noexcept
{
    while (index != animation::NO_PARENT_JOINT)
    {
        if (index == ancestor)
        {
            return true;
        }
        index = skeleton.GetJoints()[index].ParentIndex;
    }
    return false;
}

animation::RootTransform MakePlacement(float32 turn) noexcept
{
    animation::RootTransform frame{ .Translation = PLACEMENT };
    (void)math::TryFromAxisAngle({0, 1, 0}, YAW_RADIANS + turn, frame.Rotation);
    return frame;
}

} // namespace

bool IsValidAnimationEdit(const AnimationEdit& edit) noexcept
{
    return edit.CarryWeight >= 0 && edit.CarryWeight <= 1 && edit.HalfWindowSeconds >= MIN_HALF_WINDOW &&
           edit.PeakSeconds >= edit.HalfWindowSeconds && edit.PeakSeconds + edit.HalfWindowSeconds <= CLIP_SECONDS &&
           math::Abs(edit.BendRadians) <= MAX_BEND_RADIANS && math::Length(edit.OffsetWorld) <= MAX_OFFSET_METRES;
}

bool EditSampler::TryPrepare(const CharacterAssets& assets) noexcept
{
    mIsConfigured = false;
    const animation::Skeleton& skeleton = assets.Rig.Skeleton;
    if (assets.Clips.GetSize() != MOTION_COUNT || skeleton.TryFindJointIndex(CHEST, mChest) != OK ||
        skeleton.TryFindJointIndex(SHOULDER, mShoulder) != OK || skeleton.TryFindJointIndex(ELBOW, mElbow) != OK ||
        skeleton.TryFindJointIndex(WRIST, mWrist) != OK || animation::TryPrepareLocalPose(skeleton, mLocal) != OK ||
        animation::TryPrepareLocalPose(skeleton, mCarry) != OK ||
        animation::TryPrepareComponentPose(skeleton, mPose) != OK)
    {
        return false;
    }
    mStrike = 0;
    for (const content::procedural::HumanContact& contact : assets.Contacts[WALK])
    {
        if (contact.SocketId == RIGHT_SOLE && contact.BeginSeconds > 0)
        {
            mStrike = contact.BeginSeconds;
        }
    }
    bool hasPlant = false;
    for (const content::procedural::HumanContact& contact : assets.Contacts[REACH])
    {
        if (contact.SocketId == RIGHT_SOLE && contact.IsGrounded == true && contact.BeginSeconds == 0 &&
            contact.EndSeconds == CLIP_SECONDS)
        {
            hasPlant = true;
        }
    }
    if (hasPlant == false || mStrike <= 0 || mStrike >= assets.Clips[WALK].GetDurationSeconds())
    {
        return false;
    }
    // Derive the prop frame from the same authored aim grip as the playable demo.
    if (animation::TrySampleClip(assets.Clips[static_cast<usize>(Motion::Aim)], 0, mLocal) != OK ||
        animation::TryEvaluateComponentPose(skeleton, mLocal, mPose) != OK)
    {
        return false;
    }
    bool hasMain = false;
    bool hasSupport = false;
    for (const content::procedural::HumanSocket& socket : assets.Rig.Sockets)
    {
        if (socket.SocketId == RIGHT_GRIP)
        {
            mMainHand = socket.Joint;
            if (math::TryInverse(mPose.GetJoints()[mMainHand], mToolToHand) != math::MathStatus::Success)
            {
                return false;
            }
            mToolToHand.Translation = socket.Local.Translation;
            hasMain = true;
        }
        if (socket.SocketId == LEFT_GRIP)
        {
            mSupportHand = socket.Joint;
            mGripLocal = socket.Local.Translation;
            hasSupport = true;
        }
    }
    if (hasMain == false || hasSupport == false)
    {
        return false;
    }
    for (const content::procedural::HumanSocket& socket : assets.Rig.Sockets)
    {
        if (socket.SocketId == RIGHT_SOLE)
        {
            mFoot = socket.Joint;
            mSoleLocal = socket.Local.Translation;
            // Thanks to Phillips, Zhao & Badler, Interactive Real-Time Articulated Figure Manipulation
            // Using Multiple Kinematic Constraints, I3D '90 pp. 245–250, and Gleicher, Motion Editing
            // with Spacetime Constraints, I3D '97 §3. Protect the contact throughout the interval.
            // On this stationary reach the entire foot chain can stay read-only.
            // https://repository.upenn.edu/bitstreams/89f56438-7335-4fef-8584-ab6d7f4634b7/download
            // https://research.cs.wisc.edu/graphics/Papers/Gleicher/California/SpacetimeEditing.pdf
            const foundation::StaticArray<animation::ModifierSlot, CHAIN_LENGTH> chain{
                {{mShoulder, true}, {mElbow, true}, {mWrist, true}}};
            const animation::PoseModifier arm{ .Id = 1, .Kind = animation::ModifierKind::TwoBone, .Joints = chain };
            return HasAncestor(skeleton, mFoot, mShoulder) == false && mArm.TryPrepare(skeleton, {&arm, 1}) == OK;
        }
    }
    return false;
}

bool EditSampler::evaluate(const CharacterAssets& assets, EditSample& inoutSample) noexcept
{
    if (animation::TryEvaluateComponentPose(assets.Rig.Skeleton, mLocal, mPose) != OK)
    {
        return false;
    }
    const foundation::BorrowedView<const math::Affine3> joints = mPose.GetJoints();
    const math::Affine3 elbow = math::Compose(inoutSample.MeshToWorld, joints[mElbow]);
    inoutSample.ToolToWorld = math::Compose(inoutSample.MeshToWorld, math::Compose(joints[mMainHand], mToolToHand));
    inoutSample.SupportGripWorld =
        math::TransformPoint(inoutSample.MeshToWorld, math::TransformPoint(joints[mSupportHand], mGripLocal));
    inoutSample.ElbowWorld = elbow.Translation;
    // Thanks to Phillips & Badler, Jack: A Toolkit for Manipulating Articulated Figures, UIST '88
    // §§5.4–5.6. Display the same local X used for the bend, transformed through the whole hierarchy.
    // https://ohiostate.pressbooks.pub/app/uploads/sites/45/2017/09/jack-phillips.pdf#page=6
    inoutSample.AxisWorld = elbow.Columns[0];
    inoutSample.WristWorld = math::TransformPoint(inoutSample.MeshToWorld, joints[mWrist].Translation);
    inoutSample.SoleWorld =
        math::TransformPoint(inoutSample.MeshToWorld, math::TransformPoint(joints[mFoot], mSoleLocal));
    return true;
}

bool EditSampler::sampleSource(const CharacterAssets& assets, float64 seconds, EditSample& outSample) noexcept
{
    const float32 turn = mEdit.IsWalking == true && mEdit.ShouldTurn == true
                             ? static_cast<float32>(seconds / CLIP_SECONDS) * math::kPiF * 0.5F
                             : 0;
    const animation::RootTransform placement = MakePlacement(turn);
    outSample = {};
    outSample.MeshToWorld = math::ToAffine3({ .Translation = placement.Translation, .Rotation = placement.Rotation });
    if (mEdit.IsWalking == false)
    {
        return animation::TrySampleClip(assets.Clips[REACH], seconds, mLocal) == OK;
    }
    const float64 gait = mEdit.ShouldTurn == true ? seconds * TURN_RATE : seconds;
    const float64 duration = assets.Clips[WALK].GetDurationSeconds();
    const float64 cycle = math::Floor(gait / duration);
    const float64 local = gait - cycle * duration;
    // Integrate the same authored step length along a circular arc for both base and layer.
    const float32 travel = assets.Clips[WALK].GetRootEnd().Translation.Z * static_cast<float32>(gait / duration);
    Vector3 route{0, 0, travel};
    if (mEdit.ShouldTurn == true)
    {
        const float32 radius = assets.Clips[WALK].GetRootEnd().Translation.Z *
                               static_cast<float32>(CLIP_SECONDS * TURN_RATE / duration) / (math::kPiF * 0.5F);
        route = {radius * (1 - math::Cos(turn)), 0, radius * math::Sin(turn)};
    }
    outSample.MeshToWorld.Translation = PLACEMENT + math::Rotate(MakePlacement(0).Rotation, route);
    if (animation::TrySampleClip(assets.Clips[WALK], local, mLocal) != OK)
    {
        return false;
    }
    // Thanks to Heck, Kovar & Gleicher, Splicing Upper-Body Actions with Locomotion,
    // EG '06 §§3–4. Map the two foot-strike spans to the corresponding beats of carry.
    // https://graphics.cs.wisc.edu/Papers/2006/HKG06/Splicing.pdf
    const float64 phase = local < mStrike ? local / mStrike : 1 + (local - mStrike) / (duration - mStrike);
    const float64 aligned = (cycle + phase * 0.5) * duration;
    const float64 action = mEdit.ShouldAlign == true ? aligned : seconds;
    const float64 period = assets.Clips[CARRY].GetDurationSeconds();
    outSample.ActionSeconds = action - math::Floor(action / period) * period;
    if (mEdit.CarryWeight == 0)
    {
        return true;
    }
    if (animation::TrySampleClip(assets.Clips[CARRY], outSample.ActionSeconds, mCarry) != OK)
    {
        return false;
    }
    // Thanks to Burtnyk & Wein, Interactive Skeleton Techniques for Enhancing Motion Dynamics in
    // Key Frame Animation, CACM 1976 Fig. 7. https://www.cs.drexel.edu/~deb39/Classes/Papers/p564-burtnyk.pdf
    // We apply the action selectively, here to the A5 chest subtree in parent space.
    for (uint32 joint = 0; joint < mLocal.GetJointCount(); ++joint)
    {
        if (HasAncestor(assets.Rig.Skeleton, joint, mChest) == true)
        {
            math::TransformTRS value = mLocal.GetJoints()[joint];
            value.Rotation = math::SlerpShortest(value.Rotation,
                                                 mCarry.GetJoints()[joint].Rotation,
                                                 static_cast<float32>(mEdit.CarryWeight));
            if (mLocal.TrySetJoint(joint, value) != OK)
            {
                return false;
            }
        }
    }
    return true;
}

EditResult EditSampler::Configure(const CharacterAssets& assets, const AnimationEdit& edit) noexcept
{
    mIsConfigured = false;
    if (assets.Clips.GetSize() != MOTION_COUNT || mLocal.IsPrepared() == false || IsValidAnimationEdit(edit) == false)
    {
        return {"Keep the window inside 0–2 s, half-width at least 0.05 s, bend within ±0.35 rad, carry in 0–1 and "
                "displacement within 2 m."};
    }
    mEdit = edit;
    mCorrection = {};
    EditResult result;
    EditSample source;
    if (sampleSource(assets, 0, source) == false || evaluate(assets, source) == false)
    {
        return {"Reopen with the A5 neutral rig and its original motion files."};
    }
    mAnchorWorld = source.SoleWorld;
    if (edit.IsWalking == false && edit.OffsetWorld != Vector3{})
    {
        if (sampleSource(assets, edit.PeakSeconds, source) == false || evaluate(assets, source) == false)
        {
            return {"Choose a time within the reach clip."};
        }
        const Vector3 shoulder = math::TransformPoint(source.MeshToWorld, mPose.GetJoints()[mShoulder].Translation);
        animation::ModifierInput goal;
        goal.TargetWorld.Translation = source.WristWorld + edit.OffsetWorld;
        goal.PoleWorld = source.ElbowWorld - shoulder;
        const animation::ModifierTick tick
        {
            .Tick = 1,
            .Seconds = FIXED_STEP,
            .ComponentToWorld = MakePlacement(0),
            .ShouldReset = true,
        };
        if (mArm.TryStage(assets.Rig.Skeleton, mLocal, tick, {&goal, 1}) != OK || mArm.Commit() == false)
        {
            return {"Left wrist solve failed. Reduce the displacement and apply again."};
        }
        const animation::ModifierReport& report = mArm.GetReports()[0];
        result.HandError = report.PositionError;
        result.Iterations = report.Iterations;
        if (report.Result != animation::SolveResult::Reached || result.HandError > POSITION_TOLERANCE_METRES)
        {
            result.ErrorOrNull = "Left wrist unreachable. Drag closer to the shoulder.";
            return result;
        }
        const foundation::StaticArray<uint32, CORRECTION_JOINT_COUNT> chain{{mShoulder, mElbow}};
        for (usize i = 0; i < chain.GetSize(); ++i)
        {
            const uint32 index = chain[i];
            const math::Quaternion delta =
                math::Conjugate(mLocal.GetJoints()[index].Rotation) * mArm.GetPoseOrNull()->GetJoints()[index].Rotation;
            if (math::Abs(delta.W) < math::Cos(MAX_CORRECTION_RADIANS * 0.5F))
            {
                result.ErrorOrNull = "Shoulder or elbow exceeds 1.2 rad. Reduce the wrist displacement.";
                return result;
            }
            mCorrection[i] = delta;
        }
    }
    mIsConfigured = true;
    EditSample check;
    if (TrySample(assets, edit.PeakSeconds, check) == false)
    {
        mIsConfigured = false;
        return {"The planted right sole moved. Restore the original reach clip."};
    }
    if (edit.IsWalking == false)
    {
        result.SoleError = math::Length(check.SoleWorld - mAnchorWorld);
        if (edit.OffsetWorld != Vector3{})
        {
            result.HandError = math::Length(check.WristWorld - (source.WristWorld + edit.OffsetWorld));
            if (result.HandError > POSITION_TOLERANCE_METRES)
            {
                mIsConfigured = false;
                result.ErrorOrNull = "Left wrist conflicts with the local bend. Reset bend or clear the target.";
            }
        }
    }
    return result;
}

bool EditSampler::TrySample(const CharacterAssets& assets, float64 seconds, EditSample& outSample) noexcept
{
    EditSample sample;
    if (mIsConfigured == false || (seconds >= 0 && seconds <= CLIP_SECONDS) == false ||
        sampleSource(assets, seconds, sample) == false)
    {
        return false;
    }
    // Thanks to Witkin & Popović, Motion Warping, SIGGRAPH '95 pp. 105–108.
    // https://homes.cs.washington.edu/~zoran/warpage/warpage.pdf
    // Apply a local delta over the sampled source, with zero value and slope at both joins.
    const float64 distance = math::Abs(seconds - mEdit.PeakSeconds);
    if (mEdit.IsWalking == false && seconds > mEdit.PeakSeconds - mEdit.HalfWindowSeconds &&
        seconds < mEdit.PeakSeconds + mEdit.HalfWindowSeconds &&
        (mEdit.OffsetWorld != Vector3{} || mEdit.BendRadians != 0))
    {
        const float32 weight = static_cast<float32>(math::SmoothStep01(1 - distance / mEdit.HalfWindowSeconds));
        math::Quaternion bend;
        if (math::TryFromAxisAngle({1, 0, 0}, static_cast<float32>(mEdit.BendRadians) * weight, bend) !=
            math::MathStatus::Success)
        {
            return false;
        }
        const foundation::StaticArray<uint32, CORRECTION_JOINT_COUNT> chain{{mShoulder, mElbow}};
        for (usize i = 0; i < chain.GetSize(); ++i)
        {
            math::TransformTRS value = mLocal.GetJoints()[chain[i]];
            value.Rotation = value.Rotation * math::SlerpShortest(math::QuaternionIdentity(), mCorrection[i], weight);
            if (chain[i] == mElbow)
            {
                value.Rotation = value.Rotation * bend;
            }
            if (mLocal.TrySetJoint(chain[i], value) != OK)
            {
                return false;
            }
        }
    }
    if (evaluate(assets, sample) == false ||
        (mEdit.IsWalking == false && mEdit.ShouldPin == true &&
         math::Length(sample.SoleWorld - mAnchorWorld) > POSITION_TOLERANCE_METRES))
    {
        return false;
    }
    outSample = sample;
    return true;
}

const animation::ComponentPose& EditSampler::GetPose() const noexcept
{
    return mPose;
}
const animation::LocalPose& EditSampler::GetLocal() const noexcept
{
    return mLocal;
}
} // namespace ludus::character_demo
