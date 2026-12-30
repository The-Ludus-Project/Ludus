#pragma once

/// @file
/// @brief Same-build checkpoints of a RigidWorld for exact continuation, and the solver revision a replay records.
///
/// See "Checkpoints and replay" in docs/architecture/physics-rigid.md and "Performance, debugging and acceptance"
/// in docs/architecture/physics-systems.md for the replay contract.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/physics/collision/collision_checkpoint.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/continuous.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

namespace ludus::physics::rigid
{
/// @brief Revision of the rigid world's step and solver; a replay or checkpoint records it.
///
/// Advanced whenever a change can alter a tick's result for the same inputs. Revision 1 was the P2.3 Soft Step
/// solver; revision 2 iterates restitution (P2.5). Same-build replay compares results only at equal revisions.
/// Revision 4 includes joint collision policy in replay state and filters connected pairs before solving.
/// Revision 5 stabilizes the clipping reference and contact solve order for faces tied in alignment and area.
inline constexpr uint32 RIGID_SOLVER_REVISION = 5;

/// @brief A captured RigidWorld state, restorable into the same world for exact same-build continuation.
///
/// A capture holds everything a later tick reads: bodies with their integration and target state, colliders and
/// the collision hierarchy, pending commands and the last results, the published contacts with their cached
/// solver impulses, materials, sweeps and diagnostics, and the tick. Stepping a restored world with the same
/// commands reproduces the original run's state hashes (RigidWorld::ComputeStateHash) tick for tick. Solver
/// scratch is rebuilt every tick and is not captured.
///
/// TryReserve allocates for the world's capacities; capture and restore never allocate. The checkpoint holds a
/// lease on every captured collider's shape (see collision::CollisionWorldCheckpoint), and restores only into the
/// world it was reserved for. A checkpoint is not a save file: it holds this process's handles and this build's
/// layouts.
///
/// Thread affinity: as the world's owner thread, with no collision read view of the world or its store active.
class RigidWorldCheckpoint final
{
public:
    /// Construct an empty checkpoint. Does not allocate.
    RigidWorldCheckpoint() noexcept = default;
    /// Not copyable: the checkpoint holds shape leases.
    RigidWorldCheckpoint(const RigidWorldCheckpoint&) = delete;
    /// Not copyable: the checkpoint holds shape leases.
    RigidWorldCheckpoint& operator=(const RigidWorldCheckpoint&) = delete;
    /// Not movable: the checkpoint holds shape leases.
    RigidWorldCheckpoint(RigidWorldCheckpoint&&) = delete;
    /// Not movable: the checkpoint holds shape leases.
    RigidWorldCheckpoint& operator=(RigidWorldCheckpoint&&) = delete;
    /// Release the shape leases. @pre The world's store is alive and not protected by a read view.
    ~RigidWorldCheckpoint() noexcept = default;

    /// @brief Allocate storage for one capture of `world`.
    /// @return Success; InvalidPhase when the world is uninitialized or the checkpoint is already reserved; or
    /// AllocationFailure. Unchanged on failure.
    [[nodiscard]] Status TryReserve(const RigidWorld& world) noexcept;

    /// @brief Capture the world between ticks, replacing an earlier capture.
    /// @return Success; InvalidPhase when the checkpoint is not reserved, the world is not the reserved one or is
    /// not Idle, or a collision read view is active; or CapacityExceeded when a shape cannot take another lease.
    /// CapacityExceeded also means published contacts outgrew this reservation after TryGrowContactCapacity.
    /// Reserve a new checkpoint for the larger world. The earlier capture is kept on failure.
    [[nodiscard]] Status TryCapture(const RigidWorld& world) noexcept;

    /// @brief Restore the captured state into the world it was captured from.
    ///
    /// Permitted while the world is Idle or Faulted: restoring a faulted world from its last complete checkpoint
    /// returns it to Idle with the captured tick. Restore keeps any increases from TryGrowContactCapacity.
    /// The world's epoch advances past both states, so read views and
    /// epochs taken before the restore are not mistaken for current ones.
    /// @return Success; InvalidPhase when nothing is captured, the world is not the captured one, or a collision
    /// read view is active; or CapacityExceeded when a shape cannot take another lease. The world is unchanged on
    /// failure.
    [[nodiscard]] Status TryRestore(RigidWorld& inoutWorld) const noexcept;

    /// Whether the checkpoint holds a capture.
    [[nodiscard]] LUDUS_INLINE bool IsCaptured() const noexcept
    {
        return mIsCaptured;
    }

    /// The tick the restored world steps next: RigidWorld::GetNextTick() at capture.
    [[nodiscard]] LUDUS_INLINE uint64 GetTick() const noexcept
    {
        return mNextTick;
    }

    /// The solver revision of the build that captured it: RIGID_SOLVER_REVISION.
    [[nodiscard]] LUDUS_INLINE uint32 GetSolverRevision() const noexcept
    {
        return RIGID_SOLVER_REVISION;
    }

    /// RigidWorld::ComputeStateHash() of the world when it was captured.
    [[nodiscard]] LUDUS_INLINE uint64 GetStateHash() const noexcept
    {
        return mStateHash;
    }

    /// Bytes of world state the capture holds: live records of every table, collision state included.
    [[nodiscard]] usize GetCapturedBytes() const noexcept;

private:
    using BodySlot = RigidWorld::BodySlot;
    using Attachment = RigidWorld::Attachment;
    using PendingCommand = RigidWorld::PendingCommand;
    using ContactPairRecord = RigidWorld::ContactPairRecord;
    using ContactPatchRecord = RigidWorld::ContactPatchRecord;
    using ContactPointRecord = RigidWorld::ContactPointRecord;
    using MaterialEntry = RigidWorld::MaterialEntry;
    using MaterialPairEntry = RigidWorld::MaterialPairEntry;

    collision::CollisionWorldCheckpoint mCollision;
    foundation::Array<BodySlot> mBodies;
    foundation::Array<uint32> mFreeBodies;
    foundation::Array<Attachment> mAttachments;
    foundation::Array<PendingCommand> mPending;
    foundation::Array<CommandResult> mResults;
    foundation::Array<ContactPairRecord> mContactPairs;
    foundation::Array<ContactPatchRecord> mContactPatches;
    foundation::Array<ContactPointRecord> mContactPoints;
    foundation::Array<MaterialEntry> mMaterials;
    foundation::Array<MaterialPairEntry> mMaterialPairs;
    foundation::Array<SweepState> mSweeps;
    foundation::Array<RigidWorld::JointSlot> mJoints;
    foundation::Array<JointState> mJointStates;
    foundation::Array<SleepState> mSleepStates;
    usize mSleepStateCount = 0;
    usize mJointStateCount = 0;
    foundation::Array<SensorOverlap> mSensorPairs;
    foundation::Array<SensorEvent> mSensorEvents;
    ContactDiagnostics mContactDiagnostics{};
    SolverDiagnostics mSolverDiagnostics{};
    ContinuousDiagnostics mContinuousDiagnostics{};
    usize mFreeBodyCount = 0;
    usize mPendingCount = 0;
    usize mPendingHighWater = 0;
    usize mResultCount = 0;
    usize mContactPairCount = 0;
    usize mContactPatchCount = 0;
    usize mContactPointCount = 0;
    usize mMaterialCount = 0;
    usize mMaterialPairCount = 0;
    usize mSweepCount = 0;
    usize mSensorPairCount = 0;
    usize mSensorEventCount = 0;
    usize mContinuousBodyCount = 0;
    usize mLiveCount = 0;
    uint64 mOwner = 0;
    uint64 mContactTick = 0;
    uint64 mEpoch = 0;
    uint64 mNextTick = 0;
    uint64 mStateHash = 0;
    uint32 mContactSettingsRevision = 0;
    bool mIsCaptured = false;
};
} // namespace ludus::physics::rigid
