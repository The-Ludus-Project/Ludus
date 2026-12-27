#include "internal/rigid_world_joints.h"

#include "internal/rigid_world_motion.h"
#include "internal/rigid_world_sleep.h"
#include "internal/rigid_world_solver.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/physics/rigid/body.h>

namespace ludus::physics::rigid
{
namespace math = foundation::math;
namespace
{
constexpr float64 AXIS_LENGTH_TOLERANCE = 1.0e-8;
constexpr float64 MAX_SUBSTEP_FREQUENCY_FRACTION = 0.25;
constexpr float64 MAX_ANGULAR_CORRECTION_RADIANS_PER_SECOND = 6.0;

// Distinct live slots give an unordered, nonzero key. Zero marks a joint with no pair to suppress.
[[nodiscard]] uint64 MakeBodyPairKey(uint32 first, uint32 second) noexcept
{
    return static_cast<uint64>(math::Min(first, second)) * MAX_RIGID_WORLD_BODIES + math::Max(first, second);
}

[[nodiscard]] bool HasFreeAxis(JointKind kind) noexcept
{
    return kind == JointKind::Hinge || kind == JointKind::Slider;
}

[[nodiscard]] Status ValidateJoint(const JointDescription& description) noexcept
{
    if (description.Kind != JointKind::Distance && description.Kind != JointKind::Ball &&
        description.Kind != JointKind::Fixed && HasFreeAxis(description.Kind) == false)
    {
        return Status::InvalidArgument;
    }
    if ((HasFreeAxis(description.Kind) == false &&
         (description.Limit.IsEnabled == true || description.Motor.MaximumEffort != 0)) ||
        description.IsSecondWorld != description.SecondBody.IsNull())
    {
        return Status::InvalidArgument;
    }
    const Status firstFrame = internal::ValidateLocalPose(description.FirstFrame);
    if (firstFrame != Status::Success)
    {
        return firstFrame;
    }
    const Status secondFrame = internal::ValidateLocalPose(description.SecondFrame);
    if (secondFrame != Status::Success)
    {
        return secondFrame;
    }
    if (math::IsFinite(description.DistanceMeters) == false || math::IsFinite(description.Hertz) == false ||
        math::IsFinite(description.DampingRatio) == false || math::IsFinite(description.Motor.TargetSpeed) == false ||
        math::IsFinite(description.Motor.MaximumEffort) == false || math::IsFinite(description.Limit.Lower) == false ||
        math::IsFinite(description.Limit.Upper) == false || math::IsFinite(description.BreakForceNewtons) == false ||
        math::IsFinite(description.BreakTorqueNewtonMeters) == false)
    {
        return Status::NonFiniteInput;
    }
    const float64 coordinateLimit =
        description.Kind == JointKind::Hinge ? math::kPi : static_cast<float64>(collision::MAX_COORDINATE_METERS);
    const float64 speedLimit = description.Kind == JointKind::Hinge ? MAX_ANGULAR_SPEED_RADIANS_PER_SECOND
                                                                    : MAX_LINEAR_SPEED_METERS_PER_SECOND;
    if (description.Hertz <= 0 || description.Hertz > MAX_CONTACT_HERTZ || description.DampingRatio <= 0 ||
        description.DampingRatio > MAX_CONTACT_DAMPING_RATIO || description.DistanceMeters < 0 ||
        description.DistanceMeters > static_cast<float64>(collision::MAX_COORDINATE_METERS) ||
        description.Motor.MaximumEffort < 0 || description.Motor.MaximumEffort > MAX_COMMAND_COMPONENT ||
        math::Abs(description.Motor.TargetSpeed) > speedLimit || description.BreakForceNewtons < 0 ||
        description.BreakForceNewtons > MAX_COMMAND_COMPONENT || description.BreakTorqueNewtonMeters < 0 ||
        description.BreakTorqueNewtonMeters > MAX_COMMAND_COMPONENT ||
        (description.Limit.IsEnabled == true &&
         (description.Limit.Lower < -coordinateLimit || description.Limit.Upper > coordinateLimit ||
          description.Limit.Lower > description.Limit.Upper)))
    {
        return Status::OutOfRange;
    }
    return Status::Success;
}
} // namespace

RigidWorld::JointSlot* RigidWorld::findJoint(JointHandle joint) noexcept
{
    if (joint.Owner != mOwner || joint.Generation == 0 || joint.Slot >= mJoints.GetSize())
    {
        return nullptr;
    }
    JointSlot& slot = mJoints[joint.Slot];
    return slot.Generation == joint.Generation && slot.Phase != JointPhase::Free && slot.Phase != JointPhase::Retired
               ? &slot
               : nullptr;
}

Status RigidWorld::checkJointAdmission(const CommandKey& key) const noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    return key.TargetTick >= mNextTick ? Status::Success : Status::PastTick;
}

Status RigidWorld::TryEnqueueCreateJoint(const JointCreateCommand& command, JointHandle& outJoint) noexcept
{
    const Status phase = checkJointAdmission(command.Key);
    if (phase != Status::Success)
    {
        return phase;
    }
    const JointDescription& description = command.Description;
    const Status validation = ValidateJoint(description);
    if (validation != Status::Success)
    {
        return validation;
    }
    const BodySlot* firstOrNull = findLive(description.FirstBody);
    const BodySlot* secondOrNull = findLive(description.SecondBody);
    if (firstOrNull == nullptr || (description.IsSecondWorld == false && secondOrNull == nullptr))
    {
        return Status::InvalidHandle;
    }
    if (description.FirstBody == description.SecondBody ||
        (firstOrNull->Motion != MotionType::Dynamic &&
         (secondOrNull == nullptr || secondOrNull->Motion != MotionType::Dynamic)))
    {
        return Status::InvalidArgument;
    }
    for (uint32 index = 0; index < mJoints.GetSize(); ++index)
    {
        JointSlot& slot = mJoints[index];
        if (slot.Phase != JointPhase::Free)
        {
            continue;
        }
        const JointHandle joint{ .Owner = mOwner, .Slot = index, .Generation = slot.Generation };
        const Status admitted = admit(
        {
            .Key = command.Key,
            .Kind = CommandKind::CreateJoint,
            .Body = description.FirstBody,
            .Joint = joint,
        });
        if (admitted != Status::Success)
        {
            return admitted;
        }
        slot.Description = description;
        slot.CreationKey = command.Key;
        slot.Phase = JointPhase::Reserved;
        outJoint = joint;
        return Status::Success;
    }
    return Status::CapacityExceeded;
}

Status RigidWorld::TryEnqueueDestroyJoint(const JointDestroyCommand& command) noexcept
{
    const Status phase = checkJointAdmission(command.Key);
    if (phase != Status::Success)
    {
        return phase;
    }
    const JointSlot* slotOrNull = findJoint(command.Joint);
    if (slotOrNull == nullptr || slotOrNull->Phase == JointPhase::Broken)
    {
        return Status::InvalidHandle;
    }
    if (IsOrderedBefore(slotOrNull->CreationKey, command.Key) == false)
    {
        return Status::InvalidArgument;
    }
    return admit(
    {
        .Key = command.Key,
        .Kind = CommandKind::DestroyJoint,
        .Body = slotOrNull->Description.FirstBody,
        .Joint = command.Joint,
    });
}

Status RigidWorld::TryExportJoints(foundation::BorrowedView<JointState> jointBuffer,
                                   JointExportResult& outResult) const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (jointBuffer.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    const usize written = math::Min(jointBuffer.GetSize(), mJointStateCount);
    for (usize index = 0; index < written; ++index)
    {
        jointBuffer[index] = mJointStates[index];
    }
    outResult =
    {
        .Tick = mNextTick > 0 ? mNextTick - 1 : 0,
        .JointCount = mJointStateCount,
        .WrittenCount = written,
        .IsComplete = written == mJointStateCount,
    };
    return Status::Success;
}

void RigidWorldJoints::retire(RigidWorld& inoutWorld, JointSlot& inoutSlot) noexcept
{
    RigidWorldSleep::MarkWake(inoutWorld, inoutSlot.Description.FirstBody, SleepWakeReason::JointChanged);
    RigidWorldSleep::MarkWake(inoutWorld, inoutSlot.Description.SecondBody, SleepWakeReason::JointChanged);
    uint32 generation = inoutSlot.Generation;
    const foundation::identity::GenerationStatus result = foundation::identity::AdvanceGeneration(generation);
    inoutSlot = {};
    inoutSlot.Generation = generation;
    inoutSlot.Phase = result == foundation::identity::GenerationStatus::Advanced ? RigidWorld::JointPhase::Free
                                                                                 : RigidWorld::JointPhase::Retired;
}

// Detection must see the joints that will solve this tick without committing commands before capacity checks.
// Index scratch by joint slot first, so destroying one joint cannot cancel another's suppression of the pair.
void RigidWorldJoints::PrepareContactFilter(RigidWorld& inoutWorld) noexcept
{
    using Phase = RigidWorld::JointPhase;
    foundation::Array<uint64>& pairs = inoutWorld.mSuppressedBodyPairs;
    if (pairs.GetSize() == 0)
    {
        return;
    }
    const uint64 tick = inoutWorld.mNextTick;
    inoutWorld.mSuppressedBodyPairCount = 0;
    bool hasSuppression = false;
    for (usize index = 0; index < pairs.GetSize(); ++index)
    {
        const JointSlot& slot = inoutWorld.mJoints[index];
        const JointDescription& description = slot.Description;
        pairs[index] = 0;
        if (description.ShouldCollideConnected == true || description.IsSecondWorld == true ||
            (slot.Phase != Phase::Active && (slot.Phase != Phase::Reserved || slot.CreationKey.TargetTick != tick)))
        {
            continue;
        }
        if (inoutWorld.findLive(description.FirstBody) != nullptr &&
            inoutWorld.findLive(description.SecondBody) != nullptr)
        {
            pairs[index] = MakeBodyPairKey(description.FirstBody.Slot, description.SecondBody.Slot);
            hasSuppression = true;
        }
    }
    if (hasSuppression == false)
    {
        return;
    }
    for (usize index = 0; index < inoutWorld.mPendingCount; ++index)
    {
        const RigidWorld::PendingCommand& command = inoutWorld.mPending[index];
        if (command.Key.TargetTick != tick)
        {
            break;
        }
        if (command.Kind == CommandKind::DestroyJoint && inoutWorld.findJoint(command.Joint) != nullptr)
        {
            pairs[command.Joint.Slot] = 0;
        }
    }
    // Sort once per tick so each collider candidate avoids a scan of every joint.
    usize count = 0;
    for (const uint64 pair : pairs)
    {
        if (pair != 0)
        {
            pairs[count++] = pair;
        }
    }
    foundation::Sort(pairs.GetData(), count, [](uint64 first, uint64 second) noexcept { return first < second; });
    inoutWorld.mSuppressedBodyPairCount = count;
}

bool RigidWorldJoints::IsContactSuppressed(const RigidWorld& world, uint32 first, uint32 second) noexcept
{
    const uint64 key = MakeBodyPairKey(first, second);
    usize begin = 0;
    usize end = world.mSuppressedBodyPairCount;
    while (begin < end)
    {
        const usize middle = begin + (end - begin) / 2;
        const uint64 pair = world.mSuppressedBodyPairs[middle];
        if (pair == key)
        {
            return true;
        }
        if (pair < key)
        {
            begin = middle + 1;
        }
        else
        {
            end = middle;
        }
    }
    return false;
}

void RigidWorldJoints::BeginTick(RigidWorld& inoutWorld) noexcept
{
    for (JointSlot& slot : inoutWorld.mJoints)
    {
        if (slot.Phase == RigidWorld::JointPhase::Broken ||
            (slot.Phase == RigidWorld::JointPhase::Active &&
             (inoutWorld.findLive(slot.Description.FirstBody) == nullptr ||
              (slot.Description.IsSecondWorld == false &&
               inoutWorld.findLive(slot.Description.SecondBody) == nullptr))))
        {
            retire(inoutWorld, slot);
        }
        if (slot.Phase == RigidWorld::JointPhase::Active)
        {
            slot.State =
            {
                .Joint = slot.State.Joint,
                .FirstBody = slot.Description.FirstBody,
                .SecondBody = slot.Description.SecondBody,
                .Kind = slot.Description.Kind,
            };
        }
    }
}

CommandOutcome RigidWorldJoints::ApplyCommand(RigidWorld& inoutWorld,
                                              const RigidWorld::PendingCommand& command) noexcept
{
    JointSlot* slotOrNull = inoutWorld.findJoint(command.Joint);
    if (slotOrNull == nullptr)
    {
        return CommandOutcome::JointRetired;
    }
    JointSlot& slot = *slotOrNull;
    if (command.Kind == CommandKind::DestroyJoint)
    {
        retire(inoutWorld, slot);
        return CommandOutcome::Applied;
    }
    if (inoutWorld.findLive(slot.Description.FirstBody) == nullptr ||
        (slot.Description.IsSecondWorld == false && inoutWorld.findLive(slot.Description.SecondBody) == nullptr))
    {
        retire(inoutWorld, slot);
        return CommandOutcome::BodyDestroyed;
    }
    RigidWorldSleep::MarkWake(inoutWorld, slot.Description.FirstBody, SleepWakeReason::JointChanged);
    RigidWorldSleep::MarkWake(inoutWorld, slot.Description.SecondBody, SleepWakeReason::JointChanged);
    slot.Phase = RigidWorld::JointPhase::Active;
    slot.State =
    {
        .Joint = command.Joint,
        .FirstBody = slot.Description.FirstBody,
        .SecondBody = slot.Description.SecondBody,
        .Kind = slot.Description.Kind,
    };
    return CommandOutcome::Applied;
}

RigidWorldJoints::Endpoint RigidWorldJoints::resolveEndpoint(BodySlot* bodyOrNull, const BodyLocalPose& frame) noexcept
{
    const internal::Rotation frameRotation = internal::WidenNormalized(frame.OrientationBody);
    if (bodyOrNull == nullptr)
    {
        return { .RotationWorld = frameRotation, .AnchorWorld = frame.PositionBody };
    }
    const internal::Rotation bodyRotation = RigidWorldMotion::GetBodyRotation(*bodyOrNull);
    const math::Vector3d armWorld = internal::Rotate(bodyRotation, frame.PositionBody - bodyOrNull->CenterOfMassBody);
    return
    {
        .BodyOrNull = bodyOrNull,
        .RotationWorld = internal::Normalize(internal::Multiply(bodyRotation, frameRotation)),
        .AnchorWorld = bodyOrNull->CenterOfMassWorld + armWorld,
        .ArmWorld = armWorld,
    };
}

RigidWorldJoints::Geometry RigidWorldJoints::getGeometry(RigidWorld& inoutWorld,
                                                         const JointDescription& description) noexcept
{
    Geometry geometry;
    geometry.First = resolveEndpoint(inoutWorld.findLive(description.FirstBody), description.FirstFrame);
    geometry.Second = resolveEndpoint(inoutWorld.findLive(description.SecondBody), description.SecondFrame);
    geometry.FirstAxesWorld = internal::ToMatrix(geometry.First.RotationWorld);
    geometry.DeltaWorld = geometry.Second.AnchorWorld - geometry.First.AnchorWorld;
    geometry.AngularErrorWorld =
        internal::GetShortestArcVelocity(geometry.First.RotationWorld, geometry.Second.RotationWorld, 1);
    geometry.FreeCoordinate = math::Dot(geometry.FirstAxesWorld.ColumnX, geometry.DeltaWorld);
    if (description.Kind == JointKind::Hinge)
    {
        // Swing aligns the +X axes. Twist is the X/W projection of first-local relative rotation.
        // The projection vanishes for a half-turn swing. Suppress the ambiguous limit/motor until it returns.
        const internal::Rotation relative =
            internal::Multiply(internal::Conjugate(geometry.First.RotationWorld), geometry.Second.RotationWorld);
        geometry.HasFreeCoordinate =
            relative.X * relative.X + relative.W * relative.W > AXIS_LENGTH_TOLERANCE * AXIS_LENGTH_TOLERANCE;
        const float64 sign = relative.W < 0 || (relative.W == 0 && relative.X > 0) ? -1.0 : 1.0;
        geometry.FreeCoordinate = 2 * math::Atan2(relative.X * sign, relative.W * sign);
    }
    return geometry;
}

void RigidWorldJoints::addRow(JointSlot& inoutSlot, const Geometry& geometry, const RowParameters& parameters) noexcept
{
    LUDUS_ASSERT(inoutSlot.RowCount < MAX_ROWS_PER_JOINT);
    JointRow& row = inoutSlot.Rows[inoutSlot.RowCount++];
    row = {};
    row.AxisWorld = parameters.AxisWorld;
    row.Error = parameters.Error;
    row.TargetSpeed = parameters.TargetSpeed;
    row.IsAngular = parameters.IsAngular;
    row.IsMotor = parameters.IsMotor;
    row.Side = parameters.Side;
    row.MaximumMotorImpulse = parameters.MaximumImpulse;
    if (row.IsAngular == true)
    {
        row.AngularFirstWorld = -row.AxisWorld;
        row.AngularSecondWorld = row.AxisWorld;
    }
    else
    {
        row.LinearAxisWorld = row.AxisWorld;
        row.AngularFirstWorld = math::Cross(row.AxisWorld, geometry.First.ArmWorld);
        row.AngularSecondWorld = math::Cross(geometry.Second.ArmWorld, row.AxisWorld);
        if (parameters.DoesFollowFirstFrame == true)
        {
            row.AngularFirstWorld = row.AngularFirstWorld + math::Cross(row.AxisWorld, geometry.DeltaWorld);
        }
    }
    const auto inverse = [&](const Endpoint& endpoint, math::Vector3d angularWorld) noexcept {
        if (endpoint.BodyOrNull == nullptr)
        {
            return 0.0;
        }
        const BodySlot& body = *endpoint.BodyOrNull;
        const float64 linearMass = row.IsAngular == true ? 0 : body.InverseMass;
        return linearMass + math::Dot(angularWorld, RigidWorldMotion::ApplyInverseInertia(body, angularWorld));
    };
    const float64 inverseMass =
        inverse(geometry.First, row.AngularFirstWorld) + inverse(geometry.Second, row.AngularSecondWorld);
    if (inverseMass > 0 && math::IsFinite(inverseMass) == true)
    {
        row.EffectiveMass = 1.0 / inverseMass;
    }
    if (row.EffectiveMass == 0 || math::IsFinite(row.EffectiveMass) == false)
    {
        row.EffectiveMass = 0;
        inoutSlot.State.HasSingularAxis = true;
    }
}

void RigidWorldJoints::buildRows(JointSlot& inoutSlot, const Geometry& geometry, float64 seconds) noexcept
{
    inoutSlot.RowCount = 0;
    const JointDescription& description = inoutSlot.Description;
    const internal::Matrix3x3& axes = geometry.FirstAxesWorld;
    if (description.Kind == JointKind::Distance && description.DistanceMeters > 0)
    {
        const float64 distance = math::Length(geometry.DeltaWorld);
        const bool hasDirection = distance > AXIS_LENGTH_TOLERANCE;
        inoutSlot.State.HasSingularAxis = inoutSlot.State.HasSingularAxis == true || hasDirection == false;
        addRow(inoutSlot,
               geometry,
               {
                   .AxisWorld = hasDirection == true ? geometry.DeltaWorld * (1.0 / distance) : axes.ColumnX,
                   .Error = distance - description.DistanceMeters,
               });
        return;
    }

    const bool isSlider = description.Kind == JointKind::Slider;
    const auto addLinearLock = [&](math::Vector3d axisWorld) noexcept {
        addRow(inoutSlot,
               geometry,
               {
                   .AxisWorld = axisWorld,
                   .Error = math::Dot(geometry.DeltaWorld, axisWorld),
                   .DoesFollowFirstFrame = isSlider,
               });
    };
    if (isSlider == false)
    {
        addLinearLock(axes.ColumnX);
    }
    addLinearLock(axes.ColumnY);
    addLinearLock(axes.ColumnZ);

    if (description.Kind == JointKind::Ball || description.Kind == JointKind::Distance)
    {
        return;
    }
    const bool isHinge = description.Kind == JointKind::Hinge;
    math::Vector3d angularErrorWorld = geometry.AngularErrorWorld;
    if (isHinge == true)
    {
        const math::Vector3d axisSecondWorld = internal::Rotate(geometry.Second.RotationWorld, {1, 0, 0});
        const math::Vector3d crossWorld = math::Cross(axes.ColumnX, axisSecondWorld);
        const float64 sine = math::Length(crossWorld);
        const float64 cosine = math::Dot(axes.ColumnX, axisSecondWorld);
        if (sine > AXIS_LENGTH_TOLERANCE)
        {
            angularErrorWorld = crossWorld * (math::Atan2(sine, cosine) / sine);
        }
        else
        {
            angularErrorWorld = cosine < 0 ? axes.ColumnY * math::kPi : math::Vector3d{};
        }
        inoutSlot.State.HasSingularAxis =
            inoutSlot.State.HasSingularAxis == true || geometry.HasFreeCoordinate == false;
    }
    const auto addAngularLock = [&](math::Vector3d axisWorld) noexcept {
        addRow(inoutSlot,
               geometry,
               {
                   .AxisWorld = axisWorld,
                   .Error = math::Dot(angularErrorWorld, axisWorld),
                   .IsAngular = true,
               });
    };
    if (isHinge == false)
    {
        addAngularLock(axes.ColumnX);
    }
    addAngularLock(axes.ColumnY);
    addAngularLock(axes.ColumnZ);

    if (HasFreeAxis(description.Kind) == false || geometry.HasFreeCoordinate == false)
    {
        return;
    }
    const JointLimit& limit = description.Limit;
    const JointMotor& motor = description.Motor;
    if (motor.MaximumEffort > 0 && (limit.IsEnabled == false || limit.Lower != limit.Upper))
    {
        addRow(inoutSlot,
               geometry,
               {
                   .AxisWorld = axes.ColumnX,
                   .TargetSpeed = motor.TargetSpeed,
                   .MaximumImpulse = motor.MaximumEffort * seconds,
                   .IsAngular = isHinge,
                   .IsMotor = true,
                   .DoesFollowFirstFrame = isSlider,
               });
    }
    float64 lowerGap = 0;
    float64 upperGap = 0;
    if (limit.IsEnabled == true)
    {
        lowerGap = geometry.FreeCoordinate - limit.Lower;
        upperGap = limit.Upper - geometry.FreeCoordinate;
        const BodySlot* firstOrNull = geometry.First.BodyOrNull;
        const auto speedAt = [&](const Endpoint& endpoint) noexcept {
            const BodySlot* bodyOrNull = endpoint.BodyOrNull;
            if (bodyOrNull == nullptr)
            {
                return math::Vector3d{};
            }
            return isHinge == true ? bodyOrNull->AngularVelocityWorld
                                   : bodyOrNull->LinearVelocityWorld +
                                         math::Cross(bodyOrNull->AngularVelocityWorld, endpoint.ArmWorld);
        };
        float64 relativeSpeed = math::Dot(speedAt(geometry.Second) - speedAt(geometry.First), axes.ColumnX);
        if (isSlider == true && firstOrNull != nullptr)
        {
            relativeSpeed +=
                math::Dot(firstOrNull->AngularVelocityWorld, math::Cross(axes.ColumnX, geometry.DeltaWorld));
        }
        const float64 driveSpeed = motor.MaximumEffort > 0 ? motor.TargetSpeed : 0;
        const bool isLower = lowerGap <= 0 || -math::Min(relativeSpeed, driveSpeed) * seconds > lowerGap;
        const bool isUpper = upperGap <= 0 || math::Max(relativeSpeed, driveSpeed) * seconds > upperGap;
        const bool isLocked = limit.Lower == limit.Upper;
        if (isLocked == true || isLower == true || isUpper == true)
        {
            const JointRowSide side =
                isLocked == true ? JointRowSide::Bilateral
                                 : (isLower == true && (isUpper == false || lowerGap < upperGap) ? JointRowSide::Lower
                                                                                                 : JointRowSide::Upper);
            const float64 error =
                isLocked == true ? lowerGap
                                 : (side == JointRowSide::Lower ? math::Min(0.0, lowerGap) : -math::Min(0.0, upperGap));
            const float64 allowedSpeed = side == JointRowSide::Lower
                                             ? -math::Max(0.0, lowerGap) / seconds
                                             : (side == JointRowSide::Upper ? math::Max(0.0, upperGap) / seconds : 0.0);
            addRow(inoutSlot,
                   geometry,
                   {
                       .AxisWorld = axes.ColumnX,
                       .Error = error,
                       .TargetSpeed = allowedSpeed,
                       .Side = side,
                       .IsAngular = isHinge,
                       .DoesFollowFirstFrame = isSlider,
                   });
        }
    }
}

float64 RigidWorldJoints::boundRowImpulse(const JointRow& row, float64 impulse) noexcept
{
    if (row.IsMotor == true)
    {
        return math::Clamp(impulse, -row.MaximumMotorImpulse, row.MaximumMotorImpulse);
    }
    if (row.Side == JointRowSide::Lower)
    {
        return math::Max(0.0, impulse);
    }
    if (row.Side == JointRowSide::Upper)
    {
        return math::Min(0.0, impulse);
    }
    return impulse;
}

void RigidWorldJoints::applyRowImpulse(BodySlot* firstOrNull,
                                       BodySlot* secondOrNull,
                                       const JointRow& row,
                                       float64 impulse) noexcept
{
    if (firstOrNull != nullptr && firstOrNull->Motion == MotionType::Dynamic)
    {
        firstOrNull->LinearVelocityWorld =
            firstOrNull->LinearVelocityWorld - row.LinearAxisWorld * (firstOrNull->InverseMass * impulse);
        firstOrNull->AngularVelocityWorld =
            firstOrNull->AngularVelocityWorld +
            RigidWorldMotion::ApplyInverseInertia(*firstOrNull, row.AngularFirstWorld * impulse);
    }
    if (secondOrNull != nullptr && secondOrNull->Motion == MotionType::Dynamic)
    {
        secondOrNull->LinearVelocityWorld =
            secondOrNull->LinearVelocityWorld + row.LinearAxisWorld * (secondOrNull->InverseMass * impulse);
        secondOrNull->AngularVelocityWorld =
            secondOrNull->AngularVelocityWorld +
            RigidWorldMotion::ApplyInverseInertia(*secondOrNull, row.AngularSecondWorld * impulse);
    }
}

float64 RigidWorldJoints::getRowVelocity(const BodySlot* firstOrNull,
                                         const BodySlot* secondOrNull,
                                         const JointRow& row) noexcept
{
    float64 velocity = 0;
    if (firstOrNull != nullptr)
    {
        velocity += math::Dot(firstOrNull->AngularVelocityWorld, row.AngularFirstWorld) -
                    math::Dot(firstOrNull->LinearVelocityWorld, row.LinearAxisWorld);
    }
    if (secondOrNull != nullptr)
    {
        velocity += math::Dot(secondOrNull->AngularVelocityWorld, row.AngularSecondWorld) +
                    math::Dot(secondOrNull->LinearVelocityWorld, row.LinearAxisWorld);
    }
    return velocity;
}

bool RigidWorldJoints::hasAwakeEndpoint(const BodySlot* firstOrNull, const BodySlot* secondOrNull) noexcept
{
    return (firstOrNull != nullptr && firstOrNull->Motion == MotionType::Dynamic && firstOrNull->IsSleeping == false) ||
           (secondOrNull != nullptr && secondOrNull->Motion == MotionType::Dynamic &&
            secondOrNull->IsSleeping == false);
}

void RigidWorldJoints::PrepareSubstep(RigidWorld& inoutWorld, float64 seconds) noexcept
{
    for (JointSlot& slot : inoutWorld.mJoints)
    {
        if (slot.Phase != RigidWorld::JointPhase::Active)
        {
            continue;
        }
        const Geometry geometry = getGeometry(inoutWorld, slot.Description);
        const BodySlot* firstOrNull = geometry.First.BodyOrNull;
        const BodySlot* secondOrNull = geometry.Second.BodyOrNull;
        if (hasAwakeEndpoint(firstOrNull, secondOrNull) == false)
        {
            continue;
        }
        const uint32 firstRevision = firstOrNull != nullptr ? firstOrNull->TeleportRevision : 0;
        const uint32 secondRevision = secondOrNull != nullptr ? secondOrNull->TeleportRevision : 0;
        const usize previousCount =
            firstRevision == slot.FirstTeleportRevision && secondRevision == slot.SecondTeleportRevision ? slot.RowCount
                                                                                                         : 0;
        const foundation::StaticArray<JointRow, MAX_ROWS_PER_JOINT> previousRows = slot.Rows;
        slot.FirstTeleportRevision = firstRevision;
        slot.SecondTeleportRevision = secondRevision;
        const internal::Softness softness = internal::MakeSoftness(
            {
                .Hertz = math::Min(slot.Description.Hertz, MAX_SUBSTEP_FREQUENCY_FRACTION / seconds),
                .DampingRatio = slot.Description.DampingRatio,
            },
            seconds);
        slot.BiasRate = softness.BiasRate;
        slot.MassScale = softness.MassScale;
        slot.ImpulseScale = softness.ImpulseScale;
        buildRows(slot, geometry, seconds);
        for (usize index = 0; index < math::Min(previousCount, slot.RowCount); ++index)
        {
            JointRow& row = slot.Rows[index];
            const JointRow& previous = previousRows[index];
            if (row.EffectiveMass == 0 || row.IsAngular != previous.IsAngular || row.IsMotor != previous.IsMotor ||
                row.Side != previous.Side)
            {
                continue;
            }
            row.Impulse =
                boundRowImpulse(row, previous.Impulse * math::Max(0.0, math::Dot(previous.AxisWorld, row.AxisWorld)));
            applyRowImpulse(geometry.First.BodyOrNull, geometry.Second.BodyOrNull, row, row.Impulse);
        }
    }
}

void RigidWorldJoints::SolvePass(RigidWorld& inoutWorld, bool shouldUseBias) noexcept
{
    for (JointSlot& slot : inoutWorld.mJoints)
    {
        if (slot.Phase != RigidWorld::JointPhase::Active)
        {
            continue;
        }
        BodySlot* firstOrNull = inoutWorld.findLive(slot.Description.FirstBody);
        BodySlot* secondOrNull = inoutWorld.findLive(slot.Description.SecondBody);
        if (hasAwakeEndpoint(firstOrNull, secondOrNull) == false)
        {
            continue;
        }
        for (usize index = 0; index < slot.RowCount; ++index)
        {
            JointRow& row = slot.Rows[index];
            if (row.EffectiveMass == 0)
            {
                continue;
            }
            const bool shouldSoften = shouldUseBias == true && row.IsMotor == false;
            const float64 correctionLimit = row.IsAngular == true
                                                ? MAX_ANGULAR_CORRECTION_RADIANS_PER_SECOND
                                                : inoutWorld.mSettings.Solver.MaxCorrectionSpeedMetersPerSecond;
            const float64 bias =
                shouldSoften == true ? math::Clamp(slot.BiasRate * row.Error, -correctionLimit, correctionLimit) : 0;
            const float64 relative = getRowVelocity(firstOrNull, secondOrNull, row) - row.TargetSpeed;
            const float64 massScale = shouldSoften == true ? slot.MassScale : 1;
            const float64 impulseScale = shouldSoften == true ? slot.ImpulseScale : 0;
            const float64 change = -row.EffectiveMass * massScale * (relative + bias) - row.Impulse * impulseScale;
            const float64 next = boundRowImpulse(row, row.Impulse + change);
            applyRowImpulse(firstOrNull, secondOrNull, row, next - row.Impulse);
            row.Impulse = next;
        }
    }
}

void RigidWorldJoints::SampleReaction(RigidWorld& inoutWorld, float64 seconds) noexcept
{
    for (JointSlot& slot : inoutWorld.mJoints)
    {
        if (slot.Phase != RigidWorld::JointPhase::Active ||
            hasAwakeEndpoint(inoutWorld.findLive(slot.Description.FirstBody),
                             inoutWorld.findLive(slot.Description.SecondBody)) == false)
        {
            continue;
        }
        for (usize index = 0; index < slot.RowCount; ++index)
        {
            const JointRow& row = slot.Rows[index];
            const float64 effort = math::Abs(row.Impulse) / seconds;
            float64& peak = row.IsAngular == true ? slot.State.PeakTorqueNewtonMeters : slot.State.PeakForceNewtons;
            peak = math::Max(peak, effort);
            slot.State.IsMotorSaturated = slot.State.IsMotorSaturated == true ||
                                          (row.IsMotor == true && math::Abs(row.Impulse) == row.MaximumMotorImpulse);
        }
    }
}

void RigidWorldJoints::Publish(RigidWorld& inoutWorld, float64 seconds) noexcept
{
    usize count = 0;
    for (JointSlot& slot : inoutWorld.mJoints)
    {
        if (slot.Phase != RigidWorld::JointPhase::Active)
        {
            continue;
        }
        const Geometry geometry = getGeometry(inoutWorld, slot.Description);
        // Measure final geometry without changing the warm-start state.
        JointSlot sampled = slot;
        buildRows(sampled, geometry, seconds);
        JointState& state = sampled.State;
        state.AnchorFirstWorld = geometry.First.AnchorWorld;
        state.AnchorSecondWorld = geometry.Second.AnchorWorld;
        for (usize index = 0; index < sampled.RowCount; ++index)
        {
            const JointRow& row = sampled.Rows[index];
            float64& error = row.IsAngular == true ? state.MaximumAngularErrorRadians : state.MaximumLinearErrorMeters;
            float64& residual = row.IsAngular == true ? state.MaximumAngularResidualRadiansPerSecond
                                                      : state.MaximumLinearResidualMetersPerSecond;
            error = math::Max(error, math::Abs(row.Error));
            const float64 speed =
                getRowVelocity(geometry.First.BodyOrNull, geometry.Second.BodyOrNull, row) - row.TargetSpeed;
            const float64 violation =
                row.Side == JointRowSide::Lower
                    ? math::Max(0.0, -speed)
                    : (row.Side == JointRowSide::Upper ? math::Max(0.0, speed) : math::Abs(speed));
            residual = math::Max(residual, violation);
        }
        const JointDescription& description = slot.Description;
        state.HasBroken =
            (description.BreakForceNewtons > 0 && state.PeakForceNewtons > description.BreakForceNewtons) ||
            (description.BreakTorqueNewtonMeters > 0 &&
             state.PeakTorqueNewtonMeters > description.BreakTorqueNewtonMeters);
        if (state.HasBroken == true)
        {
            slot.Phase = RigidWorld::JointPhase::Broken;
        }
        inoutWorld.mJointStates[count++] = state;
    }
    inoutWorld.mJointStateCount = count;
}
} // namespace ludus::physics::rigid
