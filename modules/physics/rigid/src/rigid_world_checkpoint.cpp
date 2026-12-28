// Same-build checkpoints and the replay state hash of a RigidWorld.
//
// A checkpoint copies every table a later tick reads into storage reserved up front, so capture and restore
// allocate nothing and restore either succeeds completely or changes nothing: the collision world's restore, the
// one step that can fail (on shape leases), runs first.

#include <ludus/physics/rigid/checkpoint.h>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/collision_checkpoint.h>

#include <cstring>

namespace ludus::physics::rigid
{
namespace
{
namespace math = foundation::math;

/// Copy the first `count` elements of `source` into `inoutDestination`, whose size was reserved for them.
template <typename Element>
void CopyPrefix(const foundation::Array<Element>& source,
                usize count,
                foundation::Array<Element>& inoutDestination) noexcept
{
    LUDUS_ASSERT(count <= inoutDestination.GetSize());
    for (usize index = 0; index < count; ++index)
    {
        inoutDestination[index] = source[index];
    }
}

/// FNV-1a over the bytes of named fields.
class StateHasher final
{
public:
    void Add(uint64 value) noexcept
    {
        for (uint32 byte = 0; byte < sizeof(uint64); ++byte)
        {
            mValue ^= (value >> (byte * BITS_PER_BYTE)) & BYTE_MASK;
            mValue *= PRIME;
        }
    }

    void Add(float64 value) noexcept
    {
        uint64 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        Add(bits);
    }

    void Add(float32 value) noexcept
    {
        uint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        Add(static_cast<uint64>(bits));
    }

    void Add(math::Vector3d value) noexcept
    {
        Add(value.X);
        Add(value.Y);
        Add(value.Z);
    }

    void Add(const collision::RigidPose& pose) noexcept
    {
        Add(pose.PositionWorld);
        Add(pose.OrientationWorld.X);
        Add(pose.OrientationWorld.Y);
        Add(pose.OrientationWorld.Z);
        Add(pose.OrientationWorld.W);
    }

    void Add(const BodyHandle& body) noexcept
    {
        Add(static_cast<uint64>(body.Slot));
        Add(static_cast<uint64>(body.Generation));
    }

    void Add(const JointHandle& joint) noexcept
    {
        Add(static_cast<uint64>(joint.Slot));
        Add(static_cast<uint64>(joint.Generation));
    }

    void Add(const BodyLocalPose& pose) noexcept
    {
        Add(pose.PositionBody);
        Add(pose.OrientationBody.X);
        Add(pose.OrientationBody.Y);
        Add(pose.OrientationBody.Z);
        Add(pose.OrientationBody.W);
    }

    void Add(const collision::ColliderHandle& collider) noexcept
    {
        Add(static_cast<uint64>(collider.Slot));
        Add(static_cast<uint64>(collider.Generation));
    }

    [[nodiscard]] uint64 GetValue() const noexcept
    {
        return mValue;
    }

private:
    static constexpr uint64 OFFSET_BASIS = 14695981039346656037ULL;
    static constexpr uint64 PRIME = 1099511628211ULL;
    static constexpr uint32 BITS_PER_BYTE = 8;
    static constexpr uint64 BYTE_MASK = 0xFFU;
    uint64 mValue = OFFSET_BASIS;
};
} // namespace

uint64 RigidWorld::ComputeStateHash() const noexcept
{
    StateHasher hasher;
    hasher.Add(mNextTick);
    for (uint32 slotIndex = 0; slotIndex < mBodies.GetSize(); ++slotIndex)
    {
        const BodySlot& slot = mBodies[slotIndex];
        if (slot.IsLive == false)
        {
            continue;
        }
        hasher.Add(static_cast<uint64>(slotIndex));
        hasher.Add(static_cast<uint64>(slot.Generation));
        hasher.Add(static_cast<uint64>(slot.Motion));
        hasher.Add(slot.CenterOfMassWorld);
        hasher.Add(slot.CenterOfMassOrientationWorld.X);
        hasher.Add(slot.CenterOfMassOrientationWorld.Y);
        hasher.Add(slot.CenterOfMassOrientationWorld.Z);
        hasher.Add(slot.CenterOfMassOrientationWorld.W);
        hasher.Add(slot.LinearVelocityWorld);
        hasher.Add(slot.AngularVelocityWorld);
        hasher.Add(slot.Pose);
        hasher.Add(slot.PreviousPose);
        hasher.Add(static_cast<uint64>(slot.TeleportRevision));
        hasher.Add(static_cast<uint64>(slot.IsFollowingTarget == true ? 1U : 0U));
        if (mSettings.Sleep.IsEnabled == true)
        {
            hasher.Add(static_cast<uint64>(slot.IsSleeping == true ? 1 : 0));
            hasher.Add(slot.QuietSeconds);
            hasher.Add(static_cast<uint64>(slot.PendingWakeReason));
        }
    }
    for (usize index = 0; index < mPendingCount; ++index)
    {
        const PendingCommand& command = mPending[index];
        hasher.Add(command.Key.TargetTick);
        hasher.Add(static_cast<uint64>(command.Key.ProducerId));
        hasher.Add(static_cast<uint64>(command.Key.Sequence));
        hasher.Add(static_cast<uint64>(command.Kind));
        hasher.Add(command.Body);
        hasher.Add(static_cast<uint64>(command.Frame));
        hasher.Add(command.Linear);
        hasher.Add(command.Angular);
        hasher.Add(static_cast<uint64>(command.HasApplicationPoint == true ? 1U : 0U));
        hasher.Add(command.ApplicationPoint);
        hasher.Add(command.TargetPose);
        if (command.Joint.IsNull() == false)
        {
            hasher.Add(command.Joint);
        }
    }
    const ContactTables& contacts = mContactTables[mPublishedContacts];
    for (usize pairIndex = 0; pairIndex < contacts.PairCount; ++pairIndex)
    {
        const ContactPairRecord& pair = contacts.Pairs[pairIndex];
        hasher.Add(pair.First.Collider);
        hasher.Add(pair.Second.Collider);
        for (uint32 patchIndex = 0; patchIndex < pair.PatchCount; ++patchIndex)
        {
            const ContactPatchRecord& patch = contacts.Patches[pair.FirstPatch + patchIndex];
            hasher.Add(patch.NormalWorld);
            for (uint32 pointIndex = 0; pointIndex < patch.PointCount; ++pointIndex)
            {
                const ContactPointRecord& point = contacts.Points[patch.FirstPoint + pointIndex];
                hasher.Add(static_cast<uint64>(point.Point.FirstFeature));
                hasher.Add(static_cast<uint64>(point.Point.SecondFeature));
                hasher.Add(static_cast<uint64>(point.Point.TriangleIndex));
                hasher.Add(point.Point.PositionWorld);
                hasher.Add(point.Point.SeparationMeters);
                hasher.Add(static_cast<uint64>(point.PersistedTickCount));
                hasher.Add(point.NormalImpulse);
                hasher.Add(point.TangentImpulseWorld);
            }
        }
    }
    for (usize index = 0; index < mMaterialCount; ++index)
    {
        hasher.Add(static_cast<uint64>(mMaterials[index].Material));
        hasher.Add(mMaterials[index].Surface.Friction);
        hasher.Add(mMaterials[index].Surface.Restitution);
    }
    for (usize index = 0; index < mMaterialPairCount; ++index)
    {
        hasher.Add(static_cast<uint64>(mMaterialPairs[index].Lower));
        hasher.Add(static_cast<uint64>(mMaterialPairs[index].Higher));
        hasher.Add(mMaterialPairs[index].Mixed.Friction);
        hasher.Add(mMaterialPairs[index].Mixed.Restitution);
    }
    for (usize index = 0; index < mSensorPairCount; ++index)
    {
        const SensorOverlap& pair = mSensorPairs[index];
        hasher.Add(pair.Sensor);
        hasher.Add(pair.Other);
        hasher.Add(pair.SensorBinding);
        hasher.Add(pair.OtherBinding);
    }
    for (const JointSlot& slot : mJoints)
    {
        hasher.Add(static_cast<uint64>(slot.Phase));
        hasher.Add(static_cast<uint64>(slot.Generation));
        if (slot.Phase == JointPhase::Free || slot.Phase == JointPhase::Retired)
        {
            continue;
        }
        const JointDescription& description = slot.Description;
        hasher.Add(static_cast<uint64>(description.Kind));
        hasher.Add(description.FirstBody);
        hasher.Add(description.SecondBody);
        hasher.Add(description.FirstFrame);
        hasher.Add(description.SecondFrame);
        hasher.Add(static_cast<uint64>(description.IsSecondWorld == true ? 1 : 0));
        hasher.Add(description.DistanceMeters);
        hasher.Add(static_cast<uint64>(description.Limit.IsEnabled == true ? 1 : 0));
        hasher.Add(description.Limit.Lower);
        hasher.Add(description.Limit.Upper);
        hasher.Add(description.Motor.TargetSpeed);
        hasher.Add(description.Motor.MaximumEffort);
        hasher.Add(description.Hertz);
        hasher.Add(description.DampingRatio);
        hasher.Add(description.BreakForceNewtons);
        hasher.Add(description.BreakTorqueNewtonMeters);
        hasher.Add(static_cast<uint64>(description.ShouldCollideConnected));
        hasher.Add(static_cast<uint64>(slot.FirstTeleportRevision));
        hasher.Add(static_cast<uint64>(slot.SecondTeleportRevision));
        hasher.Add(static_cast<uint64>(slot.RowCount));
        for (usize index = 0; index < slot.RowCount; ++index)
        {
            const JointRow& row = slot.Rows[index];
            hasher.Add(row.AxisWorld);
            hasher.Add(row.Impulse);
            hasher.Add(static_cast<uint64>(row.IsAngular == true ? 1 : 0));
            hasher.Add(static_cast<uint64>(row.IsMotor == true ? 1 : 0));
            hasher.Add(static_cast<uint64>(row.Side));
        }
    }
    return hasher.GetValue();
}

Status RigidWorldCheckpoint::TryReserve(const RigidWorld& world) noexcept
{
    if (world.IsInitialized() == false || mOwner != 0)
    {
        return Status::InvalidPhase;
    }
    const RigidWorld::ContactTables& tables = world.mContactTables[0];
    foundation::Array<BodySlot> bodies;
    foundation::Array<uint32> freeBodies;
    foundation::Array<Attachment> attachments;
    foundation::Array<PendingCommand> pending;
    foundation::Array<CommandResult> results;
    foundation::Array<ContactPairRecord> pairs;
    foundation::Array<ContactPatchRecord> patches;
    foundation::Array<ContactPointRecord> points;
    foundation::Array<MaterialEntry> materials;
    foundation::Array<MaterialPairEntry> materialPairs;
    foundation::Array<SweepState> sweeps;
    foundation::Array<RigidWorld::JointSlot> joints;
    foundation::Array<JointState> jointStates;
    foundation::Array<SleepState> sleepStates;
    foundation::Array<SensorOverlap> sensorPairs;
    foundation::Array<SensorEvent> sensorEvents;
    if (bodies.TryResize(world.mBodies.GetSize()) == false ||
        freeBodies.TryResize(world.mFreeBodies.GetSize()) == false ||
        attachments.TryResize(world.mAttachments.GetSize()) == false ||
        pending.TryResize(world.mPending.GetSize()) == false || results.TryResize(world.mResults.GetSize()) == false ||
        pairs.TryResize(tables.Pairs.GetSize()) == false || patches.TryResize(tables.Patches.GetSize()) == false ||
        points.TryResize(tables.Points.GetSize()) == false ||
        materials.TryResize(world.mMaterials.GetSize()) == false ||
        materialPairs.TryResize(world.mMaterialPairs.GetSize()) == false ||
        sweeps.TryResize(world.mSweeps.GetSize()) == false || joints.TryResize(world.mJoints.GetSize()) == false ||
        jointStates.TryResize(world.mJointStates.GetSize()) == false ||
        sleepStates.TryResize(world.mSleepStates.GetSize()) == false ||
        sensorPairs.TryResize(world.mSensorPairs.GetSize()) == false ||
        sensorEvents.TryResize(world.mSensorEvents.GetSize()) == false)
    {
        return Status::AllocationFailure;
    }
    const collision::Status collision = mCollision.TryReserve(world.mCollision);
    if (collision != collision::Status::Success)
    {
        return ToRigidStatus(collision);
    }
    mBodies = foundation::Move(bodies);
    mFreeBodies = foundation::Move(freeBodies);
    mAttachments = foundation::Move(attachments);
    mPending = foundation::Move(pending);
    mResults = foundation::Move(results);
    mContactPairs = foundation::Move(pairs);
    mContactPatches = foundation::Move(patches);
    mContactPoints = foundation::Move(points);
    mMaterials = foundation::Move(materials);
    mMaterialPairs = foundation::Move(materialPairs);
    mSweeps = foundation::Move(sweeps);
    mJoints = foundation::Move(joints);
    mJointStates = foundation::Move(jointStates);
    mSleepStates = foundation::Move(sleepStates);
    mSensorPairs = foundation::Move(sensorPairs);
    mSensorEvents = foundation::Move(sensorEvents);
    mOwner = world.mOwner;
    return Status::Success;
}

Status RigidWorldCheckpoint::TryCapture(const RigidWorld& world) noexcept
{
    if (mOwner == 0 || world.mOwner != mOwner || world.mPhase != WorldPhase::Idle)
    {
        return Status::InvalidPhase;
    }
    // Check the live prefix before replacing even the collision capture and its shape leases.
    const RigidWorld::ContactTables& tables = world.mContactTables[world.mPublishedContacts];
    if (tables.PairCount > mContactPairs.GetSize() || tables.PatchCount > mContactPatches.GetSize() ||
        tables.PointCount > mContactPoints.GetSize())
    {
        return Status::CapacityExceeded;
    }
    const collision::Status collision = mCollision.TryCapture(world.mCollision);
    if (collision != collision::Status::Success)
    {
        return ToRigidStatus(collision);
    }
    CopyPrefix(world.mBodies, world.mBodies.GetSize(), mBodies);
    CopyPrefix(world.mFreeBodies, world.mFreeBodyCount, mFreeBodies);
    CopyPrefix(world.mAttachments, world.mAttachments.GetSize(), mAttachments);
    CopyPrefix(world.mPending, world.mPendingCount, mPending);
    CopyPrefix(world.mResults, world.mResultCount, mResults);
    CopyPrefix(tables.Pairs, tables.PairCount, mContactPairs);
    CopyPrefix(tables.Patches, tables.PatchCount, mContactPatches);
    CopyPrefix(tables.Points, tables.PointCount, mContactPoints);
    CopyPrefix(world.mMaterials, world.mMaterialCount, mMaterials);
    CopyPrefix(world.mMaterialPairs, world.mMaterialPairCount, mMaterialPairs);
    CopyPrefix(world.mSweeps, world.mSweepCount, mSweeps);
    CopyPrefix(world.mJoints, world.mJoints.GetSize(), mJoints);
    CopyPrefix(world.mJointStates, world.mJointStateCount, mJointStates);
    mJointStateCount = world.mJointStateCount;
    CopyPrefix(world.mSleepStates, world.mSleepStateCount, mSleepStates);
    mSleepStateCount = world.mSleepStateCount;
    CopyPrefix(world.mSensorPairs, world.mSensorPairCount, mSensorPairs);
    CopyPrefix(world.mSensorEvents, world.mSensorEventCount, mSensorEvents);
    mContactDiagnostics = world.mContactDiagnostics;
    mSolverDiagnostics = world.mSolverDiagnostics;
    mContinuousDiagnostics = world.mContinuousDiagnostics;
    mFreeBodyCount = world.mFreeBodyCount;
    mPendingCount = world.mPendingCount;
    mPendingHighWater = world.mPendingHighWater;
    mResultCount = world.mResultCount;
    mContactPairCount = tables.PairCount;
    mContactPatchCount = tables.PatchCount;
    mContactPointCount = tables.PointCount;
    mMaterialCount = world.mMaterialCount;
    mMaterialPairCount = world.mMaterialPairCount;
    mSweepCount = world.mSweepCount;
    mSensorPairCount = world.mSensorPairCount;
    mSensorEventCount = world.mSensorEventCount;
    mContinuousBodyCount = world.mContinuousBodyCount;
    mLiveCount = world.mLiveCount;
    mContactTick = world.mContactTick;
    mEpoch = world.mEpoch;
    mNextTick = world.mNextTick;
    mContactSettingsRevision = world.mContactSettingsRevision;
    mStateHash = world.ComputeStateHash();
    mIsCaptured = true;
    return Status::Success;
}

Status RigidWorldCheckpoint::TryRestore(RigidWorld& inoutWorld) const noexcept
{
    RigidWorld& world = inoutWorld;
    if (mIsCaptured == false || world.mOwner != mOwner ||
        (world.mPhase != WorldPhase::Idle && world.mPhase != WorldPhase::Faulted))
    {
        return Status::InvalidPhase;
    }
    // The only step that can fail, so it goes first: nothing below can fail or allocate.
    const collision::Status collision = mCollision.TryRestore(world.mCollision);
    if (collision != collision::Status::Success)
    {
        return ToRigidStatus(collision);
    }
    RigidWorld::ContactTables& tables = world.mContactTables[world.mPublishedContacts];
    CopyPrefix(mBodies, mBodies.GetSize(), world.mBodies);
    CopyPrefix(mFreeBodies, mFreeBodyCount, world.mFreeBodies);
    CopyPrefix(mAttachments, mAttachments.GetSize(), world.mAttachments);
    CopyPrefix(mPending, mPendingCount, world.mPending);
    CopyPrefix(mResults, mResultCount, world.mResults);
    CopyPrefix(mContactPairs, mContactPairCount, tables.Pairs);
    CopyPrefix(mContactPatches, mContactPatchCount, tables.Patches);
    CopyPrefix(mContactPoints, mContactPointCount, tables.Points);
    CopyPrefix(mMaterials, mMaterialCount, world.mMaterials);
    CopyPrefix(mMaterialPairs, mMaterialPairCount, world.mMaterialPairs);
    CopyPrefix(mSweeps, mSweepCount, world.mSweeps);
    CopyPrefix(mJoints, mJoints.GetSize(), world.mJoints);
    CopyPrefix(mJointStates, mJointStateCount, world.mJointStates);
    world.mJointStateCount = mJointStateCount;
    CopyPrefix(mSleepStates, mSleepStateCount, world.mSleepStates);
    world.mSleepStateCount = mSleepStateCount;
    CopyPrefix(mSensorPairs, mSensorPairCount, world.mSensorPairs);
    CopyPrefix(mSensorEvents, mSensorEventCount, world.mSensorEvents);
    tables.PairCount = mContactPairCount;
    tables.PatchCount = mContactPatchCount;
    tables.PointCount = mContactPointCount;
    world.mContactDiagnostics = mContactDiagnostics;
    world.mSolverDiagnostics = mSolverDiagnostics;
    world.mContinuousDiagnostics = mContinuousDiagnostics;
    world.mFreeBodyCount = mFreeBodyCount;
    world.mPendingCount = mPendingCount;
    world.mPendingHighWater = mPendingHighWater;
    world.mResultCount = mResultCount;
    world.mMaterialCount = mMaterialCount;
    world.mMaterialPairCount = mMaterialPairCount;
    world.mSweepCount = mSweepCount;
    world.mSensorPairCount = mSensorPairCount;
    world.mSensorEventCount = mSensorEventCount;
    world.mContinuousBodyCount = mContinuousBodyCount;
    world.mLiveCount = mLiveCount;
    world.mContactTick = mContactTick;
    world.mContactSettingsRevision = mContactSettingsRevision;
    world.mNextTick = mNextTick;
    world.mEpoch = math::Max(world.mEpoch, mEpoch) + 1;
    world.mPhase = WorldPhase::Idle;
    world.mFault = FaultReason::None;
    world.mFaultBody = {};
    return Status::Success;
}

usize RigidWorldCheckpoint::GetCapturedBytes() const noexcept
{
    if (mIsCaptured == false)
    {
        return 0;
    }
    usize colliderCount = 0;
    for (const BodySlot& body : mBodies)
    {
        colliderCount += body.IsLive == true ? body.ColliderCount : 0U;
    }
    return mCollision.GetCapturedBytes() + mLiveCount * sizeof(BodySlot) + mFreeBodyCount * sizeof(uint32) +
           colliderCount * sizeof(Attachment) + mPendingCount * sizeof(PendingCommand) +
           mResultCount * sizeof(CommandResult) + mContactPairCount * sizeof(ContactPairRecord) +
           mContactPatchCount * sizeof(ContactPatchRecord) + mContactPointCount * sizeof(ContactPointRecord) +
           mMaterialCount * sizeof(MaterialEntry) + mMaterialPairCount * sizeof(MaterialPairEntry) +
           mSweepCount * sizeof(SweepState) + mSensorPairCount * sizeof(SensorOverlap) +
           mSensorEventCount * sizeof(SensorEvent) + mJoints.GetSize() * sizeof(RigidWorld::JointSlot) +
           mJointStateCount * sizeof(JointState) + mSleepStateCount * sizeof(SleepState);
}
} // namespace ludus::physics::rigid
