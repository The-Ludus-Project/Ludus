#include "internal/constraints.hpp"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::animation::detail
{
namespace
{
constexpr float32 DIRECTION_EPSILON = 1e-6F;
constexpr float32 RESIDUAL_TOLERANCE = 1e-5F;
constexpr float32 ENTER_WINDOW = 0.6F;
constexpr float32 EXIT_WINDOW = 0.4F;
constexpr float32 RELEASE_SPEED_FACTOR = 2;

bool IsUnit(Vector3 value) noexcept
{
    return math::Abs(Dot(value, value) - 1) <= JOINT_ROTATION_UNIT_TOLERANCE;
}

bool IsNonnegative(float32 value) noexcept
{
    return math::IsFinite(value) == true && value >= 0;
}

float32 MeasureAngle(Vector3 from, Vector3 to) noexcept
{
    return math::Atan2(Length(Cross(from, to)), Dot(from, to));
}

float32 MeasureTurn(Vector3 from, Vector3 to, Vector3 axis) noexcept
{
    return math::Atan2(Dot(Cross(from, to), axis), Dot(from, to));
}

bool TryProject(Vector3 direction, Vector3 axis, Vector3& outUnit) noexcept
{
    const Vector3 projected = direction - axis * Dot(axis, direction);
    return TryNormalize(projected, DIRECTION_EPSILON, outUnit) == math::MathStatus::Success;
}

Vector3 ToComponent(const RootTransform& frame, Vector3 pointWorld) noexcept
{
    return Rotate(Conjugate(frame.Rotation), pointWorld - frame.Translation);
}

Quaternion LimitSwing(Vector3 from, Vector3 to, float32 limit) noexcept
{
    Quaternion swing{};
    if (TryRotationBetween(from, to, swing) != math::MathStatus::Success)
    {
        return {};
    }
    const float32 angle = MeasureAngle(from, to);
    return angle > limit ? SlerpShortest({}, swing, limit / angle) : swing;
}

AnimationStatus ApplyRotation(uint32 joint, Quaternion desired, float32 weight, LocalPose& inoutPose) noexcept
{
    if (weight == 0)
    {
        return AnimationStatus::Success;
    }
    math::TransformTRS value = inoutPose.GetJoints()[joint];
    if (TryNormalize(desired, desired) != math::MathStatus::Success)
    {
        return AnimationStatus::OutOfRange;
    }
    value.Rotation = SlerpShortest(value.Rotation, desired, weight);
    return inoutPose.TrySetJoint(joint, value);
}

struct Goal final
{
    Vector3 Point{};
    Vector3 Pole{};
    Quaternion Rotation{};
    float32 Weight = 0;
};

AnimationStatus SolveAim(const PoseModifier& operation,
                         const Goal& goal,
                         Quaternion parent,
                         Vector3 origin,
                         LocalPose& inoutPose,
                         ModifierReport& outReport) noexcept
{
    const SolverSettings& settings = operation.Settings;
    const uint32 index = operation.Joints[0].Index;
    math::TransformTRS value = inoutPose.GetJoints()[index];
    const Quaternion current = parent * value.Rotation;
    const Vector3 target = goal.Point - origin;
    // Intersect the offset local aim ray with the sphere swept by the target about the joint.
    const float32 along = Dot(settings.OffsetLocal, settings.ForwardLocal);
    const Vector3 lateral = settings.OffsetLocal - settings.ForwardLocal * along;
    const float32 square = Dot(target, target) - Dot(lateral, lateral);
    if (math::IsFinite(square) == false)
    {
        return AnimationStatus::OutOfRange;
    }
    // Tangency is reachable when the ray starts behind the joint. At the joint itself
    // there is no direction to align, even for a backward offset.
    if (square < 0 || math::Sqrt(square) <= along || target == Vector3{})
    {
        outReport.Result = Length(target) <= DIRECTION_EPSILON ? SolveResult::Degenerate : SolveResult::Unreachable;
        outReport.PositionError = Length(target - Rotate(current, settings.OffsetLocal));
        return AnimationStatus::Success;
    }
    const Vector3 ray = lateral + settings.ForwardLocal * math::Sqrt(square);
    const Quaternion swing = LimitSwing(Rotate(current, ray), target, settings.SwingLimit);
    const Quaternion aligned = swing * current;
    Vector3 axis{};
    if (TryNormalize(Rotate(aligned, ray), axis) != math::MathStatus::Success)
    {
        return AnimationStatus::OutOfRange;
    }
    Vector3 desiredUp{};
    Vector3 up{};
    Quaternion twistLocal{};
    bool hasTwistTarget = false;
    if (TryProject(goal.Pole, axis, desiredUp) == true &&
        TryProject(Rotate(aligned, settings.UpLocal), axis, up) == true)
    {
        const float32 roll = MeasureTurn(up, desiredUp, axis);
        const float32 bounded = math::Clamp(roll, -settings.TwistLimit, settings.TwistLimit);
        hasTwistTarget = true;
        if (TryFromAxisAngle(ray, bounded * goal.Weight, twistLocal) != math::MathStatus::Success)
        {
            return AnimationStatus::OutOfRange;
        }
    }
    // Thanks to Allen Chou, "Game Math: Swing-Twist Interpolation (…Sterp?)", Swing-Twist Interpolation,
    // https://allenchou.net/2018/05/game-math-swing-twist-interpolation-sterp/
    // Weight the solver's existing swing and roll separately. Twisting about the local ray before
    // swinging it keeps the offset target point on the same arc for every choice of preferred up.
    if (goal.Weight > 0)
    {
        const Quaternion weighted = goal.Weight == 1 ? aligned : SlerpShortest({}, swing, goal.Weight) * current;
        value.Rotation = Conjugate(parent) * weighted * twistLocal;
        const AnimationStatus status = inoutPose.TrySetJoint(index, value);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
    }
    const Quaternion finalRotation = parent * inoutPose.GetJoints()[index].Rotation;
    outReport.Iterations = 1;
    outReport.AngleError = MeasureAngle(Rotate(finalRotation, settings.ForwardLocal),
                                        target - Rotate(finalRotation, settings.OffsetLocal));
    if (hasTwistTarget == true && TryProject(Rotate(finalRotation, settings.UpLocal), axis, up) == true)
    {
        outReport.RollError = MeasureAngle(up, desiredUp);
    }
    if (outReport.AngleError > RESIDUAL_TOLERANCE || outReport.RollError > RESIDUAL_TOLERANCE)
    {
        outReport.Result = SolveResult::Limited;
    }
    return AnimationStatus::Success;
}

bool IsValidHit(const ContactQuery& query) noexcept
{
    return IsRigidFrame(query.PlatformToWorld) == true && IsFinite(query.PointWorld) == true &&
           IsUnit(query.NormalWorld) == true && IsNonnegative(query.RelativeSpeed) == true;
}

struct Limb final
{
    Vector3 Root{};
    Vector3 Upper{};
    Vector3 Lower{};
    float32 First = 0;
    float32 Second = 0;
    float32 MinimumReach = 0;
    float32 MaximumReach = 0;
    Quaternion Parent{};
    Quaternion Start{};
    Quaternion Middle{};
    Quaternion End{};
};

void UpdateContact(const SolverSettings& settings,
                   const ContactQuery& query,
                   const ModifierTick& tick,
                   const Limb& limb,
                   Goal& inoutGoal,
                   Vector3& outNormal,
                   ConstraintHistory& inoutHistory) noexcept
{
    const bool hasGround = query.HasHit == true && query.Tick == tick.Tick;
    const RootTransform& platform = query.PlatformToWorld;
    if (inoutHistory.Phase == ContactPhase::Free)
    {
        if (hasGround == false || query.Window < ENTER_WINDOW || query.RelativeSpeed > settings.CaptureSpeed)
        {
            return;
        }
        inoutHistory.PlatformId = query.PlatformId;
        inoutHistory.Generation = query.Generation;
        inoutHistory.AnchorPlatform = ToComponent(platform, query.PointWorld);
        inoutHistory.NormalPlatform = Rotate(Conjugate(platform.Rotation), query.NormalWorld);
        inoutHistory.Phase = ContactPhase::Planting;
    }
    const bool isSame =
        hasGround == true && query.PlatformId == inoutHistory.PlatformId && query.Generation == inoutHistory.Generation;
    if (isSame == true)
    {
        inoutHistory.AnchorWorld = platform.Translation + Rotate(platform.Rotation, inoutHistory.AnchorPlatform);
        inoutHistory.NormalWorld = Rotate(platform.Rotation, inoutHistory.NormalPlatform);
    }
    // Test the required ankle position, including the bounded tilt. A reachable sole point
    // alone can still require a hyperextended leg.
    const RootTransform& frame = tick.ComponentToWorld;
    inoutGoal.Point = ToComponent(frame, inoutHistory.AnchorWorld);
    outNormal = Rotate(Conjugate(frame.Rotation), inoutHistory.NormalWorld);
    inoutGoal.Rotation = LimitSwing(Rotate(limb.End, settings.UpLocal), outNormal, settings.SwingLimit) * limb.End;
    const Vector3 tip = inoutGoal.Point - Rotate(inoutGoal.Rotation, settings.OffsetLocal);
    const float32 distance = Length(tip - limb.Root);
    if (isSame == false || query.Window <= EXIT_WINDOW ||
        query.RelativeSpeed > settings.CaptureSpeed * RELEASE_SPEED_FACTOR ||
        distance < limb.MinimumReach - settings.ReachSlack || distance > limb.MaximumReach + settings.ReachSlack)
    {
        inoutHistory.Phase = ContactPhase::Releasing;
    }
    const float32 step = settings.RampSeconds > 0 ? tick.Seconds / settings.RampSeconds : 1;
    if (inoutHistory.Phase == ContactPhase::Releasing)
    {
        inoutHistory.Support = math::Max(0.0F, inoutHistory.Support - step);
        if (inoutHistory.Support == 0)
        {
            inoutHistory = {};
        }
    }
    else
    {
        inoutHistory.Support = math::Min(1.0F, inoutHistory.Support + step);
        if (inoutHistory.Support == 1)
        {
            inoutHistory.Phase = ContactPhase::Planted;
        }
    }
}

Vector3 SelectBend(const SolverSettings& settings,
                   const ModifierInput& input,
                   const Limb& limb,
                   const Goal& goal,
                   Vector3 axis,
                   ConstraintHistory& inoutHistory,
                   ModifierReport& outReport) noexcept
{
    Vector3 reference{};
    if (TryProject(Rotate(limb.Parent, settings.ReferenceParent), axis, reference) == false &&
        TryProject(inoutHistory.BendComponent, axis, reference) == false)
    {
        const Vector3 fallback = math::Abs(axis.X) < 0.5F ? Vector3{1, 0, 0} : Vector3{0, 1, 0};
        (void)TryProject(fallback, axis, reference);
    }
    Vector3 preferred{};
    if (TryProject(goal.Pole, axis, preferred) == false &&
        TryProject(inoutHistory.BendComponent, axis, preferred) == false)
    {
        preferred = reference;
    }
    const float32 requested = MeasureTurn(reference, preferred, axis);
    outReport.Swivel = math::Clamp(requested, input.MinimumSwivel, input.MaximumSwivel);
    if (requested != outReport.Swivel && outReport.Result == SolveResult::Reached)
    {
        outReport.Result = SolveResult::Limited;
    }
    inoutHistory.BendComponent =
        reference * math::Cos(outReport.Swivel) + Cross(axis, reference) * math::Sin(outReport.Swivel);
    return inoutHistory.BendComponent;
}

float32
SelectDistance(const Limb& limb, float32 requested, const SolverSettings& settings, ModifierReport& outReport) noexcept
{
    const float32 maximum = limb.MaximumReach;
    const float32 minimum = limb.MinimumReach;
    if (requested > maximum || requested < minimum)
    {
        outReport.Result = SolveResult::Unreachable;
    }
    const float32 band = math::Min(settings.SoftDistance, maximum - minimum);
    if (band > 0 && requested > maximum - band)
    {
        const float32 excess = requested - (maximum - band);
        return maximum - band * static_cast<float32>(math::Exp(-static_cast<foundation::float64>(excess) /
                                                               static_cast<foundation::float64>(band)));
    }
    return math::Clamp(requested, minimum, maximum);
}

AnimationStatus SolveLimb(const PoseModifier& operation,
                          const ModifierInput& input,
                          const Limb& limb,
                          const Goal& goal,
                          Vector3 normal,
                          LocalPose& inoutPose,
                          ConstraintHistory& inoutHistory,
                          ModifierReport& outReport) noexcept
{
    const SolverSettings& settings = operation.Settings;
    const bool isContact = operation.Kind == ModifierKind::Contact;
    const Vector3 offset = isContact == true ? settings.OffsetLocal : Vector3{};
    const Vector3 target = goal.Point - Rotate(goal.Rotation, offset) - limb.Root;
    const float32 requested = Length(target);
    if (math::IsFinite(requested) == false)
    {
        return AnimationStatus::OutOfRange;
    }
    Vector3 axis{};
    if (TryNormalize(target, DIRECTION_EPSILON, axis) != math::MathStatus::Success)
    {
        axis = limb.Upper / limb.First;
    }
    const float32 distance = SelectDistance(limb, requested, settings, outReport);
    const Vector3 bend = SelectBend(settings, input, limb, goal, axis, inoutHistory, outReport);
    // Law of cosines in double precision. Equal lengths at zero reach fold onto the pole.
    const foundation::float64 first = static_cast<foundation::float64>(limb.First);
    const foundation::float64 second = static_cast<foundation::float64>(limb.Second);
    const foundation::float64 span = static_cast<foundation::float64>(distance);
    const foundation::float64 along =
        span == 0 ? 0 : math::Clamp(((first - second) * (first + second) + span * span) / (2 * span), -first, first);
    const Vector3 upper = axis * static_cast<float32>(along) +
                          bend * static_cast<float32>(math::Sqrt(math::Max(0.0, first * first - along * along)));
    const Vector3 lower = axis * distance - upper;

    Quaternion startDelta{};
    Quaternion middleDelta{};
    if (TryRotationBetween(limb.Upper, upper, startDelta) != math::MathStatus::Success ||
        TryRotationBetween(Rotate(startDelta, limb.Lower), lower, middleDelta) != math::MathStatus::Success)
    {
        return AnimationStatus::OutOfRange;
    }
    const Quaternion start = startDelta * limb.Start;
    const Quaternion middle = middleDelta * startDelta * limb.Middle;
    const uint32 root = operation.Joints[0].Index;
    const uint32 elbow = operation.Joints[1].Index;
    const uint32 tip = operation.Joints[2].Index;
    const bool shouldOrient = isContact == true || settings.ShouldOrientTip == true;
    if (ApplyRotation(root, Conjugate(limb.Parent) * start, goal.Weight, inoutPose) != AnimationStatus::Success ||
        ApplyRotation(elbow, Conjugate(start) * middle, goal.Weight, inoutPose) != AnimationStatus::Success ||
        (shouldOrient == true &&
         ApplyRotation(tip, Conjugate(middle) * goal.Rotation, goal.Weight, inoutPose) != AnimationStatus::Success))
    {
        return AnimationStatus::OutOfRange;
    }
    const Quaternion accepted = limb.Parent * inoutPose.GetJoints()[root].Rotation;
    const math::TransformTRS& mid = inoutPose.GetJoints()[elbow];
    const math::TransformTRS& end = inoutPose.GetJoints()[tip];
    const Quaternion joint = accepted * mid.Rotation;
    const Quaternion rotation = joint * end.Rotation;
    const Vector3 point =
        limb.Root + Rotate(accepted, mid.Translation) + Rotate(joint, end.Translation) + Rotate(rotation, offset);
    outReport.PositionError = Length(point - goal.Point);
    if (isContact == true)
    {
        outReport.AngleError = MeasureAngle(Rotate(rotation, settings.UpLocal), normal);
    }
    else if (shouldOrient == true)
    {
        const Quaternion delta = Conjugate(rotation) * goal.Rotation;
        outReport.AngleError = 2 * math::Atan2(Length(Vector3{delta.X, delta.Y, delta.Z}), math::Abs(delta.W));
    }
    outReport.Iterations = 1;
    if (outReport.Result == SolveResult::Reached &&
        (outReport.PositionError > RESIDUAL_TOLERANCE || outReport.AngleError > RESIDUAL_TOLERANCE))
    {
        outReport.Result = SolveResult::Limited;
    }
    return AnimationStatus::Success;
}
} // namespace

bool IsRigidFrame(const RootTransform& value) noexcept
{
    return IsFinite(value.Translation) == true &&
           math::Abs(Dot(value.Rotation, value.Rotation) - 1) <= JOINT_ROTATION_UNIT_TOLERANCE;
}

bool AreValidSettings(const SolverSettings& settings) noexcept
{
    return IsUnit(settings.ForwardLocal) == true && IsUnit(settings.UpLocal) == true &&
           math::Abs(Dot(settings.ForwardLocal, settings.UpLocal)) <= JOINT_ROTATION_UNIT_TOLERANCE &&
           IsUnit(settings.ReferenceParent) == true && IsFinite(settings.OffsetLocal) == true &&
           IsNonnegative(settings.SwingLimit) == true && settings.SwingLimit <= math::kPiF &&
           IsNonnegative(settings.TwistLimit) == true && settings.TwistLimit <= math::kPiF &&
           IsNonnegative(settings.RampSeconds) == true && IsNonnegative(settings.SoftDistance) == true &&
           IsNonnegative(settings.CaptureSpeed) == true && IsNonnegative(settings.ReachSlack) == true;
}

AnimationStatus SolveConstraint(const Skeleton& skeleton,
                                const PoseModifier& operation,
                                const ModifierTick& tick,
                                const ModifierInput& input,
                                const ComponentPose& component,
                                LocalPose& inoutPose,
                                ConstraintHistory& inoutHistory,
                                ModifierReport& outReport) noexcept
{
    if (IsRigidFrame(input.TargetWorld) == false || IsFinite(input.PoleWorld) == false ||
        math::IsFinite(input.MinimumSwivel) == false || math::IsFinite(input.MaximumSwivel) == false ||
        input.MinimumSwivel < -math::kPiF || input.MaximumSwivel > math::kPiF ||
        input.MinimumSwivel > input.MaximumSwivel)
    {
        return AnimationStatus::InvalidArgument;
    }
    const uint32 root = operation.Joints[0].Index;
    const uint32 tip = operation.Joints[operation.Joints.GetSize() - 1].Index;
    Quaternion parent{};
    constexpr Vector3 UNIT_SCALE{1, 1, 1};
    for (uint32 index = tip; index != NO_PARENT_JOINT; index = skeleton.GetJoints()[index].ParentIndex)
    {
        const math::TransformTRS& local = inoutPose.GetJoints()[index];
        if (local.Scale != UNIT_SCALE)
        {
            inoutHistory = {};
            outReport.Result = SolveResult::UnsupportedScale;
            return AnimationStatus::Success;
        }
        if (index < root && TryNormalize(local.Rotation * parent, parent) != math::MathStatus::Success)
        {
            return AnimationStatus::OutOfRange;
        }
    }
    const RootTransform& frame = tick.ComponentToWorld;
    Goal goal
    {
        .Point = ToComponent(frame, input.TargetWorld.Translation),
        .Pole = Rotate(Conjugate(frame.Rotation), input.PoleWorld),
        .Rotation = Conjugate(frame.Rotation) * input.TargetWorld.Rotation,
        .Weight = operation.Overlap == SharedWrite::Yield ? 0 : input.Weight,
    };
    if (IsFinite(goal.Pole) == false)
    {
        return AnimationStatus::OutOfRange;
    }
    const Vector3 origin = component.GetJoints()[root].Translation;
    if (operation.Kind == ModifierKind::Aim)
    {
        return SolveAim(operation, goal, parent, origin, inoutPose, outReport);
    }
    const uint32 elbow = operation.Joints[1].Index;
    Limb limb{};
    limb.Root = origin;
    limb.Parent = parent;
    limb.Start = parent * inoutPose.GetJoints()[root].Rotation;
    limb.Middle = limb.Start * inoutPose.GetJoints()[elbow].Rotation;
    limb.End = limb.Middle * inoutPose.GetJoints()[tip].Rotation;
    limb.Upper = Rotate(limb.Start, inoutPose.GetJoints()[elbow].Translation);
    limb.Lower = Rotate(limb.Middle, inoutPose.GetJoints()[tip].Translation);
    limb.First = Length(limb.Upper);
    limb.Second = Length(limb.Lower);
    limb.MinimumReach = math::Abs(limb.First - limb.Second);
    limb.MaximumReach = limb.First + limb.Second;
    if (math::IsFinite(limb.MaximumReach) == false)
    {
        return AnimationStatus::OutOfRange;
    }
    if (limb.First <= DIRECTION_EPSILON || limb.Second <= DIRECTION_EPSILON)
    {
        inoutHistory = {};
        outReport.Result = SolveResult::Degenerate;
        return AnimationStatus::Success;
    }
    Vector3 normal{};
    if (operation.Kind == ModifierKind::Contact)
    {
        const ContactQuery& query = input.Query;
        if (IsNonnegative(query.Window) == false || query.Window > 1 ||
            (query.HasHit == true && query.Tick == tick.Tick && IsValidHit(query) == false))
        {
            return AnimationStatus::InvalidArgument;
        }
        const SolverSettings& settings = operation.Settings;
        UpdateContact(settings, query, tick, limb, goal, normal, inoutHistory);
        outReport.Phase = inoutHistory.Phase;
        outReport.Support = inoutHistory.Support;
        outReport.AnchorWorld = inoutHistory.AnchorWorld;
        if (inoutHistory.Phase == ContactPhase::Free)
        {
            outReport.Result = SolveResult::Inactive;
            return AnimationStatus::Success;
        }
        goal.Weight *= inoutHistory.Support;
    }
    return SolveLimb(operation, input, limb, goal, normal, inoutPose, inoutHistory, outReport);
}
} // namespace ludus::animation::detail
