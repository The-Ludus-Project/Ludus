#pragma once

/// @file
/// @brief Same-build checkpoint of a CollisionWorld: its colliders, hierarchy and free lists, for exact rollback.
///
/// See "Checkpoints and replay" in docs/architecture/physics-rigid.md. A rigid world checkpoints its collision
/// world through this class; it is public so that a game owning a CollisionWorld directly can do the same.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/status.h>

namespace ludus::physics::collision
{
/// @brief A captured CollisionWorld state that can be restored into the same world, bit for bit.
///
/// TryReserve allocates storage for the world's capacities; capturing and restoring then never allocate. The
/// checkpoint keeps one lease on every shape its captured colliders use, so the shapes stay alive while the world
/// destroys and creates colliders after the capture. The checkpoint only restores into the world it was reserved
/// for: collider handles, owner and slot identities are that world's.
///
/// Thread affinity: reserve, capture, restore and destroy on the world's owner thread, with no read view of the
/// world or its store active. Not copyable or movable: it holds leases.
class CollisionWorldCheckpoint final
{
public:
    /// Construct an empty checkpoint. Does not allocate.
    CollisionWorldCheckpoint() noexcept = default;
    /// Not copyable: the checkpoint holds leases.
    CollisionWorldCheckpoint(const CollisionWorldCheckpoint&) = delete;
    /// Not copyable: the checkpoint holds leases.
    CollisionWorldCheckpoint& operator=(const CollisionWorldCheckpoint&) = delete;
    /// Not movable: the checkpoint holds leases.
    CollisionWorldCheckpoint(CollisionWorldCheckpoint&&) = delete;
    /// Not movable: the checkpoint holds leases.
    CollisionWorldCheckpoint& operator=(CollisionWorldCheckpoint&&) = delete;
    /// Release the leases of a captured state.
    /// @pre The store is alive and no read view of it is active; checked by assertion.
    ~CollisionWorldCheckpoint() noexcept;

    /// @brief Allocate storage for one capture of `world`, which must outlive the checkpoint's use.
    /// @return Success; InvalidPhase when the world is uninitialized or the checkpoint is already reserved; or
    /// AllocationFailure. Unchanged on failure.
    [[nodiscard]] Status TryReserve(const CollisionWorld& world) noexcept;

    /// @brief Capture the world's colliders, hierarchy and free lists, replacing an earlier capture.
    /// @return Success; InvalidPhase when the checkpoint is not reserved, the world is not the reserved one, or a
    /// read view of the world or its store is active; or CapacityExceeded when a shape cannot take another lease.
    /// The earlier capture is kept on failure.
    [[nodiscard]] Status TryCapture(const CollisionWorld& world) noexcept;

    /// @brief Restore the captured state into the world it was captured from.
    ///
    /// The world's colliders become exactly the captured ones, with the same handles, poses, filters, hierarchy and
    /// free-slot order, and the world's leases follow: each captured collider takes a lease and each replaced one
    /// releases its own. The world's epoch advances past both states.
    /// @return Success; InvalidPhase when nothing is captured, the world is not the captured one, or a read view of
    /// the world or its store is active; or CapacityExceeded when a shape cannot take another lease. The world is
    /// unchanged on failure.
    [[nodiscard]] Status TryRestore(CollisionWorld& inoutWorld) const noexcept;

    /// Whether the checkpoint holds a capture.
    [[nodiscard]] LUDUS_INLINE bool IsCaptured() const noexcept
    {
        return mIsCaptured;
    }

    /// Bytes of world state the capture holds: live collider slots, hierarchy nodes and free lists.
    [[nodiscard]] usize GetCapturedBytes() const noexcept;

private:
    using Slot = CollisionWorld::Slot;
    using HierarchyNode = CollisionWorld::HierarchyNode;

    void releaseLeases() noexcept;

    GeometryStore* mStoreOrNull = nullptr;
    foundation::Array<Slot> mSlots;
    foundation::Array<uint32> mFreeSlots;
    foundation::Array<HierarchyNode> mNodes;
    foundation::Array<uint32> mFreeNodes;
    uint64 mOwner = 0;
    uint64 mEpoch = 0;
    usize mFreeSlotCount = 0;
    usize mFreeNodeCount = 0;
    usize mLiveCount = 0;
    uint32 mRoot = 0;
    bool mIsCaptured = false;
};
} // namespace ludus::physics::collision
