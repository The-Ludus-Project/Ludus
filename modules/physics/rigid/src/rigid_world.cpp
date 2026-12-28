#include <ludus/physics/rigid/rigid_world.h>

#include "internal/mass_frame.h"
#include "internal/rigid_math.h"
#include "internal/rigid_world_motion.h"
#include "internal/rigid_world_sleep.h"
#include "internal/rigid_world_solver.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/identity/handle.hpp>
#include <ludus/foundation/identity/lifetime.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::physics::rigid
{
namespace
{
namespace math = foundation::math;
using foundation::StaticArray;

Status ValidateWorldPose(const collision::RigidPose& pose) noexcept
{
    if (math::IsFinite(pose.PositionWorld) == false || math::IsFinite(pose.OrientationWorld) == false)
    {
        return Status::NonFiniteInput;
    }
    const Status position = internal::ValidatePosition(pose.PositionWorld);
    return position != Status::Success ? position : internal::ValidateOrientation(pose.OrientationWorld);
}

/// A COM velocity and an angular velocity, validated together.
struct BodyVelocity final
{
    math::Vector3d LinearWorld{};
    math::Vector3d AngularWorld{};
};

Status ValidateVelocities(const BodyVelocity& velocity) noexcept
{
    const Status linear = internal::ValidateBounded(velocity.LinearWorld, MAX_LINEAR_SPEED_METERS_PER_SECOND);
    return linear != Status::Success
               ? linear
               : internal::ValidateBounded(velocity.AngularWorld, MAX_ANGULAR_SPEED_RADIANS_PER_SECOND);
}

bool IsKnownMotion(MotionType motion) noexcept
{
    return motion == MotionType::Static || motion == MotionType::Kinematic || motion == MotionType::Dynamic;
}

bool IsKnownFrame(CommandFrame frame) noexcept
{
    return frame == CommandFrame::World || frame == CommandFrame::Body;
}

/// Number of floating-point solver tunings ValidateSolverSettings checks.
constexpr usize SOLVER_TUNING_COUNT = 5;

/// Admitted interval of a solver tuning: [Minimum, Maximum], or (Minimum, Maximum] when IsMinimumOpen.
struct TuningRange final
{
    float64 Minimum = 0.0;
    float64 Maximum = 0.0;
    bool IsMinimumOpen = false;
};

Status ValidateTuning(float64 value, const TuningRange& range) noexcept
{
    if (math::IsFinite(value) == false)
    {
        return Status::NonFiniteInput;
    }
    const bool isBelow = range.IsMinimumOpen == true ? value <= range.Minimum : value < range.Minimum;
    return isBelow == true || value > range.Maximum ? Status::OutOfRange : Status::Success;
}

Status ValidateSolverSettings(const RigidWorldSettings& settings) noexcept
{
    const ContactSolverSettings& solver = settings.Solver;
    if (solver.Response != ContactResponse::Solve && solver.Response != ContactResponse::DetectOnly)
    {
        return Status::InvalidArgument;
    }
    // Rows and islands are reserved exactly when contacts are solved.
    const bool isSolving = settings.MaxContactPairs > 0 && solver.Response == ContactResponse::Solve;
    if (isSolving != (settings.MaxSolverRows > 0) || isSolving != (settings.MaxIslands > 0) ||
        solver.IterationCount == 0 || solver.RelaxIterationCount == 0 || solver.RestitutionIterationCount == 0)
    {
        return Status::InvalidArgument;
    }
    if (settings.MaxSolverRows > MAX_RIGID_WORLD_SOLVER_ROWS || settings.MaxIslands > MAX_RIGID_WORLD_BODIES ||
        settings.MaxSurfaceMaterials > MAX_SURFACE_MATERIALS ||
        settings.MaxMaterialPairOverrides > MAX_MATERIAL_PAIR_OVERRIDES)
    {
        return Status::CapacityExceeded;
    }
    if (solver.IterationCount > MAX_SOLVER_ITERATION_COUNT || solver.RelaxIterationCount > MAX_SOLVER_ITERATION_COUNT ||
        solver.RestitutionIterationCount > MAX_SOLVER_ITERATION_COUNT)
    {
        return Status::OutOfRange;
    }
    const StaticArray<Status, SOLVER_TUNING_COUNT> tunings{
        ValidateTuning(solver.ContactHertz, { .Maximum = MAX_CONTACT_HERTZ, .IsMinimumOpen = true }),
        ValidateTuning(solver.ContactDampingRatio, { .Maximum = MAX_CONTACT_DAMPING_RATIO }),
        ValidateTuning(solver.MaxCorrectionSpeedMetersPerSecond,
                       { .Maximum = MAX_LINEAR_SPEED_METERS_PER_SECOND, .IsMinimumOpen = true }),
        ValidateTuning(solver.AllowedPenetrationMeters, { .Maximum = MAX_ALLOWED_PENETRATION_METERS }),
        ValidateTuning(solver.RestitutionThresholdMetersPerSecond, { .Maximum = MAX_LINEAR_SPEED_METERS_PER_SECOND }),
    };
    for (const Status tuning : tunings)
    {
        if (tuning != Status::Success)
        {
            return tuning;
        }
    }
    return internal::ValidateSurfaceMaterial(solver.DefaultMaterial);
}

Status ValidateContinuousSettings(const RigidWorldSettings& settings) noexcept
{
    if (settings.MaxContinuousBodies > MAX_RIGID_WORLD_BODIES)
    {
        return Status::CapacityExceeded;
    }
    if (settings.Continuous.PassBudget == 0)
    {
        return Status::InvalidArgument;
    }
    if (settings.Continuous.PassBudget > MAX_CONTINUOUS_PASS_BUDGET)
    {
        return Status::OutOfRange;
    }
    return ValidateTuning(settings.Continuous.TargetSeparationMeters,
                          { .Maximum = MAX_CONTINUOUS_TARGET_SEPARATION_METERS, .IsMinimumOpen = true });
}

/// Largest distance from a shape's origin to any point of it, meters.
float64 GetShapeRadius(const collision::ConvexShape& shape) noexcept
{
    switch (shape.Kind)
    {
        case collision::ConvexShapeKind::Sphere:
            return shape.RadiusMeters;
        case collision::ConvexShapeKind::Capsule:
            return shape.HalfHeightMeters + shape.RadiusMeters;
        case collision::ConvexShapeKind::Box:
            return math::Length(shape.HalfExtentsMeters);
        case collision::ConvexShapeKind::Hull: {
            float64 radius = 0.0;
            for (const math::Vector3 point : shape.HullOrNull->GetPointsShape())
            {
                radius = math::Max(radius,
                                   math::Length(math::Vector3d{static_cast<float64>(point.X),
                                                               static_cast<float64>(point.Y),
                                                               static_cast<float64>(point.Z)}));
            }
            return radius;
        }
    }
    return 0.0;
}

/// Check a body's continuous mode against the capability matrix, and find the radius its sweep needs: the largest
/// distance from the COM to any point of a solid collider.
Status PrepareContinuous(const collision::GeometryStore& store,
                         const BodyDescription& description,
                         math::Vector3d centerOfMassBody,
                         float64& outRadius) noexcept
{
    outRadius = 0.0;
    if (description.Continuous == ContinuousMode::Discrete)
    {
        return Status::Success;
    }
    if (description.Continuous != ContinuousMode::AgainstStatic &&
        description.Continuous != ContinuousMode::AgainstMoving)
    {
        return Status::InvalidArgument;
    }
    if (description.Continuous == ContinuousMode::AgainstMoving || description.Motion != MotionType::Dynamic)
    {
        return Status::Unsupported;
    }
    float64 radius = 0.0;
    for (const BodyColliderDescription& collider : description.Colliders)
    {
        collision::ConvexShape shape;
        if (store.TryGetConvexShape(collider.Shape, shape) != collision::Status::Success)
        {
            // Only a triangle mesh has no convex description: a moving mesh is not swept.
            return Status::Unsupported;
        }
        if (collider.Participation.IsSolid == true)
        {
            radius =
                math::Max(radius, math::Length(collider.Pose.PositionBody - centerOfMassBody) + GetShapeRadius(shape));
        }
    }
    outRadius = radius;
    return Status::Success;
}

Status ValidateSettings(const RigidWorldSettings& settings) noexcept
{
    if (settings.MaxBodies == 0 || settings.MaxColliders == 0 || settings.MaxPendingCommands == 0 ||
        settings.SubstepCount == 0)
    {
        return Status::InvalidArgument;
    }
    if (settings.MaxBodies > MAX_RIGID_WORLD_BODIES ||
        settings.MaxColliders > collision::MAX_COLLISION_WORLD_COLLIDERS ||
        settings.MaxPendingCommands > MAX_PENDING_COMMANDS)
    {
        return Status::CapacityExceeded;
    }
    if (math::IsFinite(settings.TickSeconds) == false)
    {
        return Status::NonFiniteInput;
    }
    if (settings.TickSeconds < MIN_TICK_SECONDS || settings.TickSeconds > MAX_TICK_SECONDS ||
        settings.SubstepCount > MAX_SUBSTEP_COUNT)
    {
        return Status::OutOfRange;
    }
    // Contact generation is either off, with no capacity, or has room for pairs and points.
    if ((settings.MaxContactPairs == 0) != (settings.MaxContactPoints == 0))
    {
        return Status::InvalidArgument;
    }
    if (settings.MaxContactPairs > MAX_RIGID_WORLD_CONTACT_PAIRS ||
        settings.MaxContactPoints > MAX_RIGID_WORLD_CONTACT_POINTS)
    {
        return Status::CapacityExceeded;
    }
    if (math::IsFinite(settings.ContactOffsetMeters) == false)
    {
        return Status::NonFiniteInput;
    }
    if (settings.ContactOffsetMeters < 0.0 || settings.ContactOffsetMeters > collision::MAX_CONTACT_OFFSET_METERS)
    {
        return Status::OutOfRange;
    }
    const Status solver = ValidateSolverSettings(settings);
    if (solver != Status::Success)
    {
        return solver;
    }
    const Status continuous = ValidateContinuousSettings(settings);
    if (continuous != Status::Success)
    {
        return continuous;
    }
    return internal::ValidateBounded(settings.GravityWorld, MAX_GRAVITY_COMPONENT_METERS_PER_SECOND_SQUARED);
}

/// Whether a collider contributes to its dynamic body's composed mass.
bool IsMassSource(const BodyColliderDescription& collider) noexcept
{
    return collider.ShouldContributeMass == true && collider.Participation.IsSensor == false;
}

/// World placement of a collider attached at `localPose` to a body at `bodyPose`.
collision::RigidPose ComposePose(const collision::RigidPose& bodyPose, const BodyLocalPose& localPose) noexcept
{
    const internal::Rotation body = internal::WidenNormalized(bodyPose.OrientationWorld);
    const internal::Rotation local = internal::WidenNormalized(localPose.OrientationBody);
    return
    {
        .PositionWorld = bodyPose.PositionWorld + internal::Rotate(body, localPose.PositionBody),
        .OrientationWorld = internal::Narrow(internal::Normalize(internal::Multiply(body, local))),
    };
}

/// Validated colliders of a new body and, for a dynamic body composed from colliders, their mass parts.
struct ColliderPreparation final
{
    StaticArray<MassPart, MAX_BODY_COLLIDERS> Parts{};
    usize PartCount = 0;
};

Status PrepareColliders(const collision::GeometryStore& store,
                        const BodyDescription& description,
                        bool shouldTrackSensors,
                        ColliderPreparation& outPreparation) noexcept
{
    const bool isComposed = description.Motion == MotionType::Dynamic && description.Mass == MassSource::Colliders;
    outPreparation.PartCount = 0;
    for (const BodyColliderDescription& collider : description.Colliders)
    {
        const Status pose = internal::ValidateLocalPose(collider.Pose);
        if (pose != Status::Success)
        {
            return pose;
        }
        collision::ShapeKind kind = collision::ShapeKind::TriangleMesh;
        if (store.TryGetKind(collider.Shape, kind) != collision::Status::Success)
        {
            return Status::InvalidHandle;
        }
        if ((collider.Participation.IsSolid == true && collider.Participation.IsSensor == true) ||
            collider.Filter.CategoryBits == 0)
        {
            return Status::InvalidArgument;
        }
        if (shouldTrackSensors == true && collider.Participation.IsSensor == true &&
            kind == collision::ShapeKind::TriangleMesh)
        {
            return Status::Unsupported;
        }
        if (isComposed == false || IsMassSource(collider) == false)
        {
            continue;
        }
        // A triangle mesh is an open or unqualified surface, never a mass source.
        if (kind == collision::ShapeKind::TriangleMesh)
        {
            return Status::InvalidMassProperties;
        }
        collision::ConvexShape shape;
        const collision::Status resolved = store.TryGetConvexShape(collider.Shape, shape);
        LUDUS_ASSERT(resolved == collision::Status::Success);
        (void)resolved;
        MassPart& part = outPreparation.Parts[outPreparation.PartCount];
        const Status mass =
            TryComputeShapeMassProperties(shape, collider.DensityKilogramsPerCubicMeter, part.Properties);
        if (mass != Status::Success)
        {
            return mass;
        }
        part.Pose = collider.Pose;
        ++outPreparation.PartCount;
    }
    return Status::Success;
}
} // namespace

RigidWorld::~RigidWorld() noexcept
{
    // The owned collision world releases every collider's shape lease and asserts that no read view is active.
}

Status RigidWorld::TryInitialize(collision::GeometryStore& inoutStore, const RigidWorldSettings& settings) noexcept
{
    if (IsInitialized() == true || inoutStore.IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (settings.MaxSensorPairs > MAX_RIGID_WORLD_SENSOR_PAIRS ||
        (settings.MaxSensorPairs == 0 && settings.ShouldEmitSensorStay == true))
    {
        return Status::InvalidArgument;
    }
    if (settings.MaxJoints > MAX_RIGID_WORLD_JOINTS)
    {
        return Status::CapacityExceeded;
    }
    const Status validation = ValidateSettings(settings);
    if (validation != Status::Success)
    {
        return validation;
    }
    const Status sleepValidation = RigidWorldSleep::ValidateSettings(settings.Sleep);
    if (sleepValidation != Status::Success)
    {
        return sleepValidation;
    }
    foundation::Array<SleepComponent> sleepComponents;
    foundation::Array<SleepState> sleepStates;
    const usize sleepCapacity = settings.Sleep.IsEnabled == true ? settings.MaxBodies : 0;
    if (sleepComponents.TryResize(sleepCapacity) == false || sleepStates.TryResize(sleepCapacity) == false)
    {
        return Status::AllocationFailure;
    }
    foundation::Array<JointSlot> joints;
    foundation::Array<JointState> jointStates;
    foundation::Array<uint64> suppressedBodyPairs;
    if (joints.TryResize(settings.MaxJoints) == false || jointStates.TryResize(settings.MaxJoints) == false ||
        suppressedBodyPairs.TryResize(settings.MaxJoints) == false)
    {
        return Status::AllocationFailure;
    }
    foundation::Array<BodySlot> bodies;
    foundation::Array<uint32> freeBodies;
    foundation::Array<Attachment> attachments;
    foundation::Array<PendingCommand> pending;
    foundation::Array<CommandResult> results;
    if (bodies.TryResize(settings.MaxBodies) == false || freeBodies.TryResize(settings.MaxBodies) == false ||
        attachments.TryResize(settings.MaxColliders) == false ||
        pending.TryResize(settings.MaxPendingCommands) == false ||
        results.TryResize(settings.MaxPendingCommands) == false)
    {
        return Status::AllocationFailure;
    }
    // Two generations of contacts: the published one and the scratch a Step fills. A patch holds at least one
    // point, so the point capacity also bounds the patches. One collider has at most every other as a candidate.
    StaticArray<ContactTables, 2> contactTables{};
    foundation::Array<collision::ColliderHandle> contactCandidates;
    for (ContactTables& tables : contactTables)
    {
        if (tables.Pairs.TryResize(settings.MaxContactPairs) == false ||
            tables.Patches.TryResize(settings.MaxContactPoints) == false ||
            tables.Points.TryResize(settings.MaxContactPoints) == false)
        {
            return Status::AllocationFailure;
        }
    }
    foundation::Array<SensorOverlap> sensorPairs;
    foundation::Array<SensorOverlap> sensorScratch;
    foundation::Array<SensorEvent> sensorEvents;
    if (sensorPairs.TryResize(settings.MaxSensorPairs) == false ||
        sensorScratch.TryResize(settings.MaxSensorPairs) == false ||
        sensorEvents.TryResize(static_cast<usize>(settings.MaxSensorPairs) * 2) == false)
    {
        return Status::AllocationFailure;
    }
    if ((settings.MaxContactPairs > 0 || settings.MaxSensorPairs > 0) &&
        contactCandidates.TryResize(settings.MaxColliders) == false)
    {
        return Status::AllocationFailure;
    }
    // Solver scratch: one body record per slot, one manifold per patch (a patch holds at least one point), one point
    // record per CONTACT_POINT_ROW_COUNT rows, and the islands. Materials are reserved even without contacts.
    foundation::Array<SolverBody> solverBodies;
    foundation::Array<SolverManifold> solverManifolds;
    foundation::Array<SolverPoint> solverPoints;
    foundation::Array<IslandRecord> islands;
    foundation::Array<MaterialEntry> materials;
    foundation::Array<MaterialPairEntry> materialPairs;
    const bool isSolving = settings.MaxSolverRows > 0;
    if ((isSolving == true && (solverBodies.TryResize(settings.MaxBodies) == false ||
                               solverManifolds.TryResize(settings.MaxContactPoints) == false ||
                               solverPoints.TryResize(settings.MaxSolverRows / CONTACT_POINT_ROW_COUNT) == false ||
                               islands.TryResize(settings.MaxIslands) == false)) ||
        materials.TryResize(settings.MaxSurfaceMaterials) == false ||
        materialPairs.TryResize(settings.MaxMaterialPairOverrides) == false)
    {
        return Status::AllocationFailure;
    }
    // Continuous collision: every substep's motion of each continuous body, one sweep record each, and candidates.
    foundation::Array<SweepSegment> sweepSegments;
    foundation::Array<SweepState> sweeps;
    foundation::Array<collision::ColliderHandle> sweepCandidates;
    if (settings.MaxContinuousBodies > 0 &&
        (sweepSegments.TryResize(static_cast<usize>(settings.MaxContinuousBodies) * settings.SubstepCount) == false ||
         sweeps.TryResize(settings.MaxContinuousBodies) == false ||
         sweepCandidates.TryResize(settings.MaxColliders) == false))
    {
        return Status::AllocationFailure;
    }
    for (uint32 index = 0; index < settings.MaxBodies; ++index)
    {
        freeBodies[index] = settings.MaxBodies - 1 - index;
    }
    uint64 owner = 0;
    if (foundation::identity::TryIssueLifetimeId(owner) != foundation::identity::LifetimeIdStatus::Success)
    {
        return Status::IdentityExhausted;
    }
    // Initialize the collision world last: it cannot be uninitialized again, so nothing may fail after it.
    const collision::Status collision = mCollision.TryInitialize(inoutStore, { .MaxColliders = settings.MaxColliders });
    if (collision != collision::Status::Success)
    {
        return ToRigidStatus(collision);
    }
    mSleepComponents = foundation::Move(sleepComponents);
    mSleepStates = foundation::Move(sleepStates);
    mJoints = foundation::Move(joints);
    mJointStates = foundation::Move(jointStates);
    mSuppressedBodyPairs = foundation::Move(suppressedBodyPairs);
    mBodies = foundation::Move(bodies);
    mFreeBodies = foundation::Move(freeBodies);
    mAttachments = foundation::Move(attachments);
    mPending = foundation::Move(pending);
    mResults = foundation::Move(results);
    mContactTables = foundation::Move(contactTables);
    mContactCandidates = foundation::Move(contactCandidates);
    mSensorPairs = foundation::Move(sensorPairs);
    mSensorScratch = foundation::Move(sensorScratch);
    mSensorEvents = foundation::Move(sensorEvents);
    mSolverBodies = foundation::Move(solverBodies);
    mSolverManifolds = foundation::Move(solverManifolds);
    mSolverPoints = foundation::Move(solverPoints);
    mIslands = foundation::Move(islands);
    mMaterials = foundation::Move(materials);
    mMaterialPairs = foundation::Move(materialPairs);
    mSweepSegments = foundation::Move(sweepSegments);
    mSweeps = foundation::Move(sweeps);
    mSweepCandidates = foundation::Move(sweepCandidates);
    mFreeBodyCount = settings.MaxBodies;
    mStoreOrNull = &inoutStore;
    mSettings = settings;
    mOwner = owner;
    mPhase = WorldPhase::Idle;
    return Status::Success;
}

Status RigidWorld::checkMutable() const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (mPhase == WorldPhase::Faulted)
    {
        return Status::Faulted;
    }
    return mCollision.GetReaderCount() > 0 ? Status::InvalidPhase : Status::Success;
}

const RigidWorld::BodySlot* RigidWorld::findLive(BodyHandle body) const noexcept
{
    if (mOwner == 0 || body.Owner != mOwner || body.Generation == 0 || body.Slot >= mBodies.GetSize())
    {
        return nullptr;
    }
    const BodySlot& slot = mBodies[body.Slot];
    return slot.IsLive == true && slot.Generation == body.Generation ? &slot : nullptr;
}

RigidWorld::BodySlot* RigidWorld::findLive(BodyHandle body) noexcept
{
    return IsAlive(body) == true ? &mBodies[body.Slot] : nullptr;
}

bool RigidWorld::IsAlive(BodyHandle body) const noexcept
{
    return findLive(body) != nullptr;
}

void RigidWorld::destroyColliders(ColliderChain chain) noexcept
{
    uint32 colliderSlot = chain.FirstCollider;
    for (uint32 index = 0; index < chain.ColliderCount; ++index)
    {
        Attachment& attachment = mAttachments[colliderSlot];
        const collision::Status destroyed = mCollision.TryDestroyCollider(attachment.Collider);
        LUDUS_ASSERT(destroyed == collision::Status::Success);
        (void)destroyed;
        const uint32 next = attachment.Next;
        attachment = Attachment{};
        colliderSlot = next;
    }
}

Status RigidWorld::TryCreateBody(const BodyDescription& description, BodyHandle& outBody) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    // Collider creation leases from the store, which a read view of any world on it protects.
    if (mStoreOrNull->GetReaderCount() > 0)
    {
        return Status::InvalidPhase;
    }
    if (IsKnownMotion(description.Motion) == false ||
        (description.Mass != MassSource::Colliders && description.Mass != MassSource::Explicit) ||
        description.Colliders.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    const Status pose = ValidateWorldPose(description.Pose);
    if (pose != Status::Success)
    {
        return pose;
    }
    const Status velocity = ValidateVelocities(
        { .LinearWorld = description.LinearVelocityWorld, .AngularWorld = description.AngularVelocityWorld });
    if (velocity != Status::Success)
    {
        return velocity;
    }
    const math::Vector3d zero{};
    if (description.Motion == MotionType::Static &&
        (description.LinearVelocityWorld != zero || description.AngularVelocityWorld != zero))
    {
        return Status::InvalidArgument;
    }
    if (math::IsFinite(description.GravityScale) == false)
    {
        return Status::NonFiniteInput;
    }
    if (math::Abs(description.GravityScale) > MAX_GRAVITY_SCALE)
    {
        return Status::OutOfRange;
    }
    if (description.Colliders.GetSize() > MAX_BODY_COLLIDERS)
    {
        return Status::CapacityExceeded;
    }
    ColliderPreparation preparation;
    const Status colliders = PrepareColliders(*mStoreOrNull, description, mSettings.MaxSensorPairs > 0, preparation);
    if (colliders != Status::Success)
    {
        return colliders;
    }
    internal::PrincipalFrame frame{};
    if (description.Motion == MotionType::Dynamic)
    {
        MassProperties properties = description.ExplicitMass;
        if (description.Mass == MassSource::Colliders)
        {
            if (preparation.PartCount == 0)
            {
                return Status::InvalidMassProperties;
            }
            const Status composed = TryComposeMassProperties(
                foundation::BorrowedView<const MassPart>(preparation.Parts.GetData(), preparation.PartCount),
                properties);
            if (composed != Status::Success)
            {
                return composed;
            }
        }
        const Status principal = internal::ComputePrincipalFrame(properties, frame);
        if (principal != Status::Success)
        {
            return principal;
        }
    }
    float64 continuousRadius = 0.0;
    const Status continuous = PrepareContinuous(*mStoreOrNull, description, frame.CenterOfMassBody, continuousRadius);
    if (continuous != Status::Success)
    {
        return continuous;
    }
    const usize colliderCount = description.Colliders.GetSize();
    if (mFreeBodyCount == 0 || mCollision.GetColliderCount() + colliderCount > mSettings.MaxColliders ||
        (description.Continuous != ContinuousMode::Discrete && mContinuousBodyCount == mSettings.MaxContinuousBodies))
    {
        return Status::CapacityExceeded;
    }
    const collision::RigidPose bodyPose
    {
        .PositionWorld = description.Pose.PositionWorld,
        .OrientationWorld = internal::Narrow(internal::WidenNormalized(description.Pose.OrientationWorld)),
    };
    // Create every collider before publishing the body, and roll back on any failure.
    const uint32 slotIndex = mFreeBodies[mFreeBodyCount - 1];
    uint32 firstCollider = 0;
    uint32 previousCollider = 0;
    for (usize index = 0; index < colliderCount; ++index)
    {
        const BodyColliderDescription& collider = description.Colliders[index];
        collision::ColliderHandle handle;
        const collision::Status created = mCollision.TryCreateCollider(
            {
                .Shape = collider.Shape,
                .Pose = ComposePose(bodyPose, collider.Pose),
                .Participation = collider.Participation,
                .Filter = collider.Filter,
                .IsEnabled = collider.IsEnabled,
                .Binding = collider.Binding,
            },
            handle);
        if (created != collision::Status::Success)
        {
            destroyColliders({ .FirstCollider = firstCollider, .ColliderCount = static_cast<uint32>(index) });
            return ToRigidStatus(created);
        }
        mAttachments[handle.Slot] =
        {
            .Collider = handle,
            .Pose = collider.Pose,
            .Shape = collider.Shape,
            .Body = slotIndex,
            .Material = collider.Material,
        };
        if (index == 0)
        {
            firstCollider = handle.Slot;
        }
        else
        {
            mAttachments[previousCollider].Next = handle.Slot;
        }
        previousCollider = handle.Slot;
    }
    --mFreeBodyCount;
    BodySlot& slot = mBodies[slotIndex];
    const uint32 generation = slot.Generation;
    slot = BodySlot{};
    slot.Generation = generation;
    slot.Binding = description.Binding;
    slot.Motion = description.Motion;
    slot.GravityScale = description.GravityScale;
    if (description.Motion == MotionType::Dynamic)
    {
        slot.MassKilograms = frame.MassKilograms;
        slot.InverseMass = 1.0 / frame.MassKilograms;
        slot.PrincipalMoments = frame.PrincipalMoments;
        slot.CenterOfMassBody = frame.CenterOfMassBody;
        slot.BodyFromCenterOfMass = RigidWorldMotion::ToValue(frame.BodyFromCenterOfMass);
    }
    RigidWorldMotion::PlaceCenterOfMass(slot, bodyPose);
    slot.LinearVelocityWorld = description.LinearVelocityWorld;
    slot.AngularVelocityWorld = description.AngularVelocityWorld;
    slot.Pose = bodyPose;
    slot.PreviousPose = bodyPose;
    slot.FirstCollider = firstCollider;
    slot.ColliderCount = static_cast<uint32>(colliderCount);
    slot.Continuous = description.Continuous;
    slot.ContinuousRadius = continuousRadius;
    mContinuousBodyCount += description.Continuous != ContinuousMode::Discrete ? 1U : 0U;
    slot.IsLive = true;
    ++mLiveCount;
    ++mEpoch;
    outBody = { .Owner = mOwner, .Slot = slotIndex, .Generation = slot.Generation };
    return Status::Success;
}

Status RigidWorld::TryDestroyBody(BodyHandle body) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    if (mStoreOrNull->GetReaderCount() > 0)
    {
        return Status::InvalidPhase;
    }
    BodySlot* slotOrNull = findLive(body);
    if (slotOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    destroyColliders({ .FirstCollider = slotOrNull->FirstCollider, .ColliderCount = slotOrNull->ColliderCount });
    uint32 generation = slotOrNull->Generation;
    mContinuousBodyCount -= slotOrNull->Continuous != ContinuousMode::Discrete ? 1U : 0U;
    *slotOrNull = BodySlot{};
    --mLiveCount;
    ++mEpoch;
    // A slot destroyed at the terminal generation is retired: it never returns to the free stack.
    if (foundation::identity::AdvanceGeneration(generation) == foundation::identity::GenerationStatus::Advanced)
    {
        mFreeBodies[mFreeBodyCount] = body.Slot;
        ++mFreeBodyCount;
    }
    slotOrNull->Generation = generation;
    return Status::Success;
}

Status RigidWorld::TryTeleportBody(BodyHandle body, const collision::RigidPose& pose) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    BodySlot* slotOrNull = findLive(body);
    if (slotOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status validation = ValidateWorldPose(pose);
    if (validation != Status::Success)
    {
        return validation;
    }
    const collision::RigidPose placed
    {
        .PositionWorld = pose.PositionWorld,
        .OrientationWorld = internal::Narrow(internal::WidenNormalized(pose.OrientationWorld)),
    };
    BodySlot& slot = *slotOrNull;
    RigidWorldMotion::PlaceCenterOfMass(slot, placed);
    slot.Pose = placed;
    slot.PreviousPose = placed;
    // A teleport is discontinuous: contacts cached before it must not be matched after it.
    ++slot.TeleportRevision;
    RigidWorldSleep::MarkWake(*this, body, SleepWakeReason::Teleport);
    const Status colliders = RigidWorldMotion::PoseColliders(*this, slot);
    // The pose was validated and no read view is active, so every collider accepts it.
    LUDUS_ASSERT(colliders == Status::Success);
    (void)colliders;
    ++mEpoch;
    return Status::Success;
}

Status RigidWorld::TrySetColliderMaterial(collision::ColliderHandle collider, uint32 material) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    if (mCollision.IsAlive(collider) == false)
    {
        return Status::InvalidHandle;
    }
    mAttachments[collider.Slot].Material = material;
    ++mEpoch;
    return Status::Success;
}

Status RigidWorld::TrySetBodyVelocity(BodyHandle body,
                                      math::Vector3d linearVelocityWorld,
                                      math::Vector3d angularVelocityWorld) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    BodySlot* slotOrNull = findLive(body);
    if (slotOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (slotOrNull->Motion == MotionType::Static)
    {
        return Status::InvalidArgument;
    }
    const Status validation =
        ValidateVelocities({ .LinearWorld = linearVelocityWorld, .AngularWorld = angularVelocityWorld });
    if (validation != Status::Success)
    {
        return validation;
    }
    slotOrNull->LinearVelocityWorld = linearVelocityWorld;
    slotOrNull->AngularVelocityWorld = angularVelocityWorld;
    slotOrNull->IsFollowingTarget = false;
    RigidWorldSleep::MarkWake(*this, body, SleepWakeReason::Force);
    ++mEpoch;
    return Status::Success;
}

Status RigidWorld::checkAdmission(const CommandKey& key, BodyHandle body, MotionType motion) const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (mPhase == WorldPhase::Faulted)
    {
        return Status::Faulted;
    }
    if (key.TargetTick < mNextTick)
    {
        return Status::PastTick;
    }
    const BodySlot* slotOrNull = findLive(body);
    if (slotOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    return slotOrNull->Motion == motion ? Status::Success : Status::InvalidArgument;
}

Status RigidWorld::admit(const PendingCommand& command) noexcept
{
    // Binary search for the first pending key that does not order before the new one.
    usize low = 0;
    usize high = mPendingCount;
    while (low < high)
    {
        const usize middle = low + (high - low) / 2;
        if (IsOrderedBefore(mPending[middle].Key, command.Key) == true)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    if (low < mPendingCount && mPending[low].Key == command.Key)
    {
        return Status::DuplicateCommand;
    }
    if (mPendingCount == mPending.GetSize())
    {
        return Status::CapacityExceeded;
    }
    for (usize index = mPendingCount; index > low; --index)
    {
        mPending[index] = mPending[index - 1];
    }
    mPending[low] = command;
    ++mPendingCount;
    mPendingHighWater = math::Max(mPendingHighWater, mPendingCount);
    return Status::Success;
}

namespace
{
/// The frame, two vectors and optional point shared by force and impulse commands.
struct CommandValues final
{
    CommandFrame Frame = CommandFrame::World;
    math::Vector3d Linear{};
    math::Vector3d Angular{};
    bool HasApplicationPoint = false;
    math::Vector3d ApplicationPoint{};
};

Status ValidateCommandValues(const CommandValues& values) noexcept
{
    if (IsKnownFrame(values.Frame) == false)
    {
        return Status::InvalidArgument;
    }
    const Status linear = internal::ValidateBounded(values.Linear, MAX_COMMAND_COMPONENT);
    if (linear != Status::Success)
    {
        return linear;
    }
    const Status angular = internal::ValidateBounded(values.Angular, MAX_COMMAND_COMPONENT);
    if (angular != Status::Success)
    {
        return angular;
    }
    return values.HasApplicationPoint == true ? internal::ValidatePosition(values.ApplicationPoint) : Status::Success;
}
} // namespace

Status RigidWorld::TryEnqueueForce(const ForceCommand& command) noexcept
{
    const Status admission = checkAdmission(command.Key, command.Body, MotionType::Dynamic);
    if (admission != Status::Success)
    {
        return admission;
    }
    const CommandValues commandValues
    {
        .Frame = command.Frame,
        .Linear = command.ForceInFrame,
        .Angular = command.TorqueInFrame,
        .HasApplicationPoint = command.HasApplicationPoint,
        .ApplicationPoint = command.ApplicationPointInFrame,
    };
    const Status values = ValidateCommandValues(commandValues);
    if (values != Status::Success)
    {
        return values;
    }
    const PendingCommand pending
    {
        .Key = command.Key,
        .Kind = CommandKind::Force,
        .Body = command.Body,
        .Frame = command.Frame,
        .Linear = command.ForceInFrame,
        .Angular = command.TorqueInFrame,
        .HasApplicationPoint = command.HasApplicationPoint,
        .ApplicationPoint = command.ApplicationPointInFrame,
    };
    return admit(pending);
}

Status RigidWorld::TryEnqueueImpulse(const ImpulseCommand& command) noexcept
{
    const Status admission = checkAdmission(command.Key, command.Body, MotionType::Dynamic);
    if (admission != Status::Success)
    {
        return admission;
    }
    const CommandValues commandValues
    {
        .Frame = command.Frame,
        .Linear = command.LinearImpulseInFrame,
        .Angular = command.AngularImpulseInFrame,
        .HasApplicationPoint = command.HasApplicationPoint,
        .ApplicationPoint = command.ApplicationPointInFrame,
    };
    const Status values = ValidateCommandValues(commandValues);
    if (values != Status::Success)
    {
        return values;
    }
    const PendingCommand pending
    {
        .Key = command.Key,
        .Kind = CommandKind::Impulse,
        .Body = command.Body,
        .Frame = command.Frame,
        .Linear = command.LinearImpulseInFrame,
        .Angular = command.AngularImpulseInFrame,
        .HasApplicationPoint = command.HasApplicationPoint,
        .ApplicationPoint = command.ApplicationPointInFrame,
    };
    return admit(pending);
}

Status RigidWorld::TrySetKinematicTarget(const KinematicTargetCommand& command) noexcept
{
    const Status admission = checkAdmission(command.Key, command.Body, MotionType::Kinematic);
    if (admission != Status::Success)
    {
        return admission;
    }
    const Status pose = ValidateWorldPose(command.TargetPose);
    if (pose != Status::Success)
    {
        return pose;
    }
    const PendingCommand pending
    {
        .Key = command.Key,
        .Kind = CommandKind::KinematicTarget,
        .Body = command.Body,
        .TargetPose = command.TargetPose,
    };
    return admit(pending);
}

StepResult RigidWorld::Step() noexcept
{
    return RigidWorldMotion::Step(*this);
}

Status RigidWorld::TryGetBodyState(BodyHandle body, BodyState& outState) const noexcept
{
    if (IsAlive(body) == false)
    {
        return Status::InvalidHandle;
    }
    outState = RigidWorldMotion::MakeState(*this, body.Slot);
    return Status::Success;
}

Status RigidWorld::TryGetBodyMass(BodyHandle body, BodyMassInfo& outInfo) const noexcept
{
    const BodySlot* slotOrNull = findLive(body);
    if (slotOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    outInfo =
    {
        .Motion = slotOrNull->Motion,
        .Frame =
        {
            .MassKilograms = slotOrNull->MassKilograms,
            .BodyFromCenterOfMass =
            {
                .PositionBody = slotOrNull->CenterOfMassBody,
                .OrientationBody =
                    internal::Narrow(RigidWorldMotion::ToRotation(slotOrNull->BodyFromCenterOfMass)),
            },
            .PrincipalMomentsKilogramMetersSquared = slotOrNull->PrincipalMoments,
        },
    };
    return Status::Success;
}

Status RigidWorld::TryGetBodyColliders(BodyHandle body,
                                       foundation::BorrowedView<collision::ColliderHandle> colliderBuffer,
                                       usize& outColliderCount) const noexcept
{
    const BodySlot* slotOrNull = findLive(body);
    if (slotOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (colliderBuffer.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    uint32 colliderSlot = slotOrNull->FirstCollider;
    for (uint32 index = 0; index < slotOrNull->ColliderCount && index < colliderBuffer.GetSize(); ++index)
    {
        colliderBuffer[index] = mAttachments[colliderSlot].Collider;
        colliderSlot = mAttachments[colliderSlot].Next;
    }
    outColliderCount = slotOrNull->ColliderCount;
    return Status::Success;
}

Status RigidWorld::TryGetInterpolatedPose(BodyHandle body, float64 alpha, collision::RigidPose& outPose) const noexcept
{
    const BodySlot* slotOrNull = findLive(body);
    if (slotOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (math::IsFinite(alpha) == false)
    {
        return Status::NonFiniteInput;
    }
    if (alpha < 0.0 || alpha > 1.0)
    {
        return Status::OutOfRange;
    }
    const internal::Rotation previous = internal::WidenNormalized(slotOrNull->PreviousPose.OrientationWorld);
    internal::Rotation current = internal::WidenNormalized(slotOrNull->Pose.OrientationWorld);
    const float64 dot =
        previous.X * current.X + previous.Y * current.Y + previous.Z * current.Z + previous.W * current.W;
    if (dot < 0.0)
    {
        current = {-current.X, -current.Y, -current.Z, -current.W};
    }
    const float64 keep = 1.0 - alpha;
    const internal::Rotation blended{keep * previous.X + alpha * current.X,
                                     keep * previous.Y + alpha * current.Y,
                                     keep * previous.Z + alpha * current.Z,
                                     keep * previous.W + alpha * current.W};
    outPose =
    {
        .PositionWorld = slotOrNull->PreviousPose.PositionWorld * keep + slotOrNull->Pose.PositionWorld * alpha,
        .OrientationWorld = internal::Narrow(internal::Normalize(blended)),
    };
    return Status::Success;
}

Status RigidWorld::TryExportBodyStates(foundation::BorrowedView<BodyState> stateBuffer,
                                       BodyExportResult& outResult) const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (stateBuffer.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    usize written = 0;
    for (uint32 slotIndex = 0; slotIndex < mBodies.GetSize() && written < stateBuffer.GetSize(); ++slotIndex)
    {
        if (mBodies[slotIndex].IsLive == true)
        {
            stateBuffer[written] = RigidWorldMotion::MakeState(*this, slotIndex);
            ++written;
        }
    }
    outResult =
    {
        .BodyCount = mLiveCount,
        .WrittenCount = written,
        .IsComplete = written == mLiveCount,
        .NextTick = mNextTick,
    };
    return Status::Success;
}

foundation::BorrowedView<const CommandResult> RigidWorld::GetCommandResults() const noexcept
{
    return {mResults.GetData(), mResultCount};
}

Status RigidWorld::TryAcquireCollisionReadView(collision::CollisionReadView& outView) noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    return ToRigidStatus(mCollision.TryAcquireReadView(outView));
}

RigidWorldDiagnostics RigidWorld::GetDiagnostics() const noexcept
{
    return
    {
        .Phase = mPhase,
        .NextTick = mNextTick,
        .Epoch = mEpoch,
        .BodyCount = mLiveCount,
        .PendingCommandCount = mPendingCount,
        .PendingCommandHighWater = mPendingHighWater,
        .LastCommandResultCount = mResultCount,
        .Fault = mFault,
        .FaultBody = mFaultBody,
    };
}
} // namespace ludus::physics::rigid
