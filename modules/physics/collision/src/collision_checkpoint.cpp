// Same-build checkpoints of a CollisionWorld: a copy of its slots, hierarchy and free lists, with leases that keep
// the captured shapes alive.

#include <ludus/physics/collision/collision_checkpoint.h>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/physics/collision/geometry_store.h>

namespace ludus::physics::collision
{
namespace
{
/// Copy the first `count` elements of `source` into `inoutDestination`, whose capacity was reserved for them.
template <typename Element>
void CopyPrefix(const foundation::Array<Element>& source,
                usize count,
                foundation::Array<Element>& inoutDestination) noexcept
{
    if (inoutDestination.GetSize() != count)
    {
        const bool isResized = inoutDestination.TryResize(count);
        LUDUS_ASSERT(isResized == true);
        (void)isResized;
    }
    for (usize index = 0; index < count; ++index)
    {
        inoutDestination[index] = source[index];
    }
}
} // namespace

CollisionWorldCheckpoint::~CollisionWorldCheckpoint() noexcept
{
    releaseLeases();
}

void CollisionWorldCheckpoint::releaseLeases() noexcept
{
    if (mIsCaptured == false)
    {
        return;
    }
    for (const Slot& slot : mSlots)
    {
        if (slot.IsLive == true)
        {
            const Status released = mStoreOrNull->TryRelease(slot.Description.Shape);
            LUDUS_ASSERT(released == Status::Success);
            (void)released;
        }
    }
    mIsCaptured = false;
}

Status CollisionWorldCheckpoint::TryReserve(const CollisionWorld& world) noexcept
{
    if (world.IsInitialized() == false || mOwner != 0)
    {
        return Status::InvalidPhase;
    }
    foundation::Array<Slot> slots;
    foundation::Array<uint32> freeSlots;
    foundation::Array<HierarchyNode> nodes;
    foundation::Array<uint32> freeNodes;
    if (slots.TryResize(world.mSlots.GetSize()) == false || freeSlots.TryResize(world.mSlots.GetSize()) == false ||
        nodes.TryResize(world.mNodes.GetSize()) == false || freeNodes.TryResize(world.mNodes.GetSize()) == false)
    {
        return Status::AllocationFailure;
    }
    mSlots = foundation::Move(slots);
    mFreeSlots = foundation::Move(freeSlots);
    mNodes = foundation::Move(nodes);
    mFreeNodes = foundation::Move(freeNodes);
    mStoreOrNull = world.mStoreOrNull;
    mOwner = world.mOwner;
    return Status::Success;
}

Status CollisionWorldCheckpoint::TryCapture(const CollisionWorld& world) noexcept
{
    if (mOwner == 0 || world.mOwner != mOwner || world.mReaderCount > 0 || mStoreOrNull->GetReaderCount() > 0)
    {
        return Status::InvalidPhase;
    }
    // Lease the new capture's shapes before releasing the old capture's, so that shared shapes never drop to zero.
    for (usize index = 0; index < world.mSlots.GetSize(); ++index)
    {
        const Slot& slot = world.mSlots[index];
        if (slot.IsLive == false)
        {
            continue;
        }
        const Status retained = mStoreOrNull->TryRetain(slot.Description.Shape);
        if (retained != Status::Success)
        {
            for (usize undo = 0; undo < index; ++undo)
            {
                if (world.mSlots[undo].IsLive == true)
                {
                    const Status released = mStoreOrNull->TryRelease(world.mSlots[undo].Description.Shape);
                    LUDUS_ASSERT(released == Status::Success);
                    (void)released;
                }
            }
            return retained;
        }
    }
    releaseLeases();
    CopyPrefix(world.mSlots, world.mSlots.GetSize(), mSlots);
    CopyPrefix(world.mFreeSlots, world.mFreeSlots.GetSize(), mFreeSlots);
    CopyPrefix(world.mNodes, world.mNodes.GetSize(), mNodes);
    CopyPrefix(world.mFreeNodes, world.mFreeNodes.GetSize(), mFreeNodes);
    mFreeSlotCount = world.mFreeSlots.GetSize();
    mFreeNodeCount = world.mFreeNodes.GetSize();
    mRoot = world.mRoot;
    mEpoch = world.mEpoch;
    mLiveCount = world.mLiveCount;
    mIsCaptured = true;
    return Status::Success;
}

Status CollisionWorldCheckpoint::TryRestore(CollisionWorld& inoutWorld) const noexcept
{
    CollisionWorld& world = inoutWorld;
    if (mIsCaptured == false || world.mOwner != mOwner || world.mReaderCount > 0 || mStoreOrNull->GetReaderCount() > 0)
    {
        return Status::InvalidPhase;
    }
    // The restored colliders take leases first; the replaced colliders release theirs only once all succeeded.
    for (usize index = 0; index < mSlots.GetSize(); ++index)
    {
        if (mSlots[index].IsLive == false)
        {
            continue;
        }
        const Status retained = mStoreOrNull->TryRetain(mSlots[index].Description.Shape);
        if (retained != Status::Success)
        {
            for (usize undo = 0; undo < index; ++undo)
            {
                if (mSlots[undo].IsLive == true)
                {
                    const Status released = mStoreOrNull->TryRelease(mSlots[undo].Description.Shape);
                    LUDUS_ASSERT(released == Status::Success);
                    (void)released;
                }
            }
            return retained;
        }
    }
    for (const Slot& slot : world.mSlots)
    {
        if (slot.IsLive == true)
        {
            const Status released = mStoreOrNull->TryRelease(slot.Description.Shape);
            LUDUS_ASSERT(released == Status::Success);
            (void)released;
        }
    }
    CopyPrefix(mSlots, mSlots.GetSize(), world.mSlots);
    CopyPrefix(mFreeSlots, mFreeSlotCount, world.mFreeSlots);
    CopyPrefix(mNodes, mNodes.GetSize(), world.mNodes);
    CopyPrefix(mFreeNodes, mFreeNodeCount, world.mFreeNodes);
    world.mRoot = mRoot;
    world.mLiveCount = mLiveCount;
    world.mEpoch = foundation::math::Max(world.mEpoch, mEpoch) + 1;
    return Status::Success;
}

usize CollisionWorldCheckpoint::GetCapturedBytes() const noexcept
{
    if (mIsCaptured == false)
    {
        return 0;
    }
    const usize usedNodes = mNodes.GetSize() - mFreeNodeCount;
    return mLiveCount * sizeof(Slot) + usedNodes * sizeof(HierarchyNode) +
           (mFreeSlotCount + mFreeNodeCount) * sizeof(uint32);
}
} // namespace ludus::physics::collision
