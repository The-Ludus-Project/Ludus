#include "internal/rigid_world_sensors.h"

namespace ludus::physics::rigid
{
namespace
{
[[nodiscard]] bool IsBefore(collision::ColliderHandle first, collision::ColliderHandle second) noexcept
{
    return first.Slot < second.Slot || (first.Slot == second.Slot && first.Generation < second.Generation);
}

[[nodiscard]] bool IsBefore(const SensorOverlap& first, const SensorOverlap& second) noexcept
{
    return first.Sensor == second.Sensor ? IsBefore(first.Other, second.Other) : IsBefore(first.Sensor, second.Sensor);
}

[[nodiscard]] SensorExitReason GetExitReason(const collision::CollisionWorld& world, const SensorOverlap& pair) noexcept
{
    collision::ColliderDescription sensor;
    collision::ColliderDescription other;
    const collision::Status sensorStatus = world.TryGetCollider(pair.Sensor, sensor);
    const collision::Status otherStatus = world.TryGetCollider(pair.Other, other);
    if (sensorStatus != collision::Status::Success || otherStatus != collision::Status::Success)
    {
        return SensorExitReason::Destroyed;
    }
    if (sensor.IsEnabled == false || sensor.Participation.IsSensor == false || other.IsEnabled == false ||
        (other.Participation.IsSensor == false && other.Participation.IsSolid == false))
    {
        return SensorExitReason::Disabled;
    }
    if (collision::ShouldCollide(sensor.Filter, other.Filter) == false)
    {
        return SensorExitReason::Filtered;
    }
    return SensorExitReason::Separation;
}

} // namespace

Status RigidWorldSensors::Publish(RigidWorld& inoutWorld, usize& outRequiredCount) noexcept
{
    RigidWorld& world = inoutWorld;
    outRequiredCount = 0;
    if (world.mSettings.MaxSensorPairs == 0)
    {
        return Status::Success;
    }

    foundation::Array<SensorOverlap>& pending = world.mSensorScratch;
    usize pairCount = 0;
    const foundation::BorrowedView<collision::ColliderHandle> candidates{
        world.mContactCandidates.GetData(),
        world.mContactCandidates.GetSize(),
    };
    collision::CollisionReadView view;
    const collision::Status acquired = world.mCollision.TryAcquireReadView(view);
    if (acquired != collision::Status::Success)
    {
        return ToRigidStatus(acquired);
    }
    for (const RigidWorld::Attachment& attachment : world.mAttachments)
    {
        if (attachment.Collider.Owner == 0)
        {
            continue;
        }
        collision::ColliderDescription sensor;
        if (world.mCollision.TryGetCollider(attachment.Collider, sensor) != collision::Status::Success)
        {
            return Status::InvalidHandle;
        }
        if (sensor.IsEnabled == false || sensor.Participation.IsSensor == false)
        {
            continue;
        }
        collision::ContactCandidateResult result;
        const collision::Status found = view.FindSensorCandidates(attachment.Collider, candidates, result);
        if (found != collision::Status::Success || result.IsComplete == false)
        {
            return found == collision::Status::Success ? Status::InvalidArgument : ToRigidStatus(found);
        }
        for (usize index = 0; index < result.WrittenCount; ++index)
        {
            const collision::ColliderHandle otherHandle = candidates[index];
            if (world.mAttachments[otherHandle.Slot].Body == attachment.Body)
            {
                continue;
            }
            collision::SeparationResult separation;
            const collision::Status measured = view.MeasureSeparation(
                { .Moving = attachment.Collider, .MovingPoseWorld = sensor.Pose, .Other = otherHandle },
                separation);
            if (measured != collision::Status::Success)
            {
                return ToRigidStatus(measured);
            }
            if (separation.IsWithinReach == false || separation.SeparationMeters >= 0)
            {
                continue;
            }
            collision::ColliderDescription other;
            if (world.mCollision.TryGetCollider(otherHandle, other) != collision::Status::Success)
            {
                return Status::InvalidHandle;
            }
            if (pairCount < pending.GetSize())
            {
                pending[pairCount] =
                {
                    .Sensor = attachment.Collider,
                    .Other = otherHandle,
                    .SensorBinding = sensor.Binding,
                    .OtherBinding = other.Binding,
                };
            }
            ++pairCount;
        }
    }
    if (pairCount > pending.GetSize())
    {
        outRequiredCount = pairCount;
        return Status::CapacityExceeded;
    }
    usize previous = 0;
    usize current = 0;
    usize eventCount = 0;
    while (previous < world.mSensorPairCount || current < pairCount)
    {
        if (previous < world.mSensorPairCount &&
            (current == pairCount || IsBefore(world.mSensorPairs[previous], pending[current]) == true))
        {
            const SensorOverlap& ended = world.mSensorPairs[previous++];
            SensorExitReason reason = GetExitReason(world.mCollision, ended);
            if (reason == SensorExitReason::Destroyed &&
                ((world.mAttachments[ended.Sensor.Slot].Collider.Owner != 0 &&
                  world.mAttachments[ended.Sensor.Slot].Collider != ended.Sensor) ||
                 (world.mAttachments[ended.Other.Slot].Collider.Owner != 0 &&
                  world.mAttachments[ended.Other.Slot].Collider != ended.Other)))
            {
                reason = SensorExitReason::Replaced;
            }
            world.mSensorEvents[eventCount++] = { .Pair = ended, .Kind = SensorEventKind::End, .ExitReason = reason };
        }
        else if (current < pairCount && (previous == world.mSensorPairCount ||
                                         IsBefore(pending[current], world.mSensorPairs[previous]) == true))
        {
            world.mSensorEvents[eventCount++] = { .Pair = pending[current++], .Kind = SensorEventKind::Begin };
        }
        else
        {
            if (world.mSettings.ShouldEmitSensorStay == true)
            {
                world.mSensorEvents[eventCount++] = { .Pair = pending[current], .Kind = SensorEventKind::Stay };
            }
            ++previous;
            ++current;
        }
    }
    world.mSensorPairs.Swap(pending);
    world.mSensorPairCount = pairCount;
    world.mSensorEventCount = eventCount;
    return Status::Success;
}

Status RigidWorld::TrySetColliderEnabled(collision::ColliderHandle collider, bool isEnabled) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    const Status status = ToRigidStatus(mCollision.TrySetColliderEnabled(collider, isEnabled));
    if (status == Status::Success)
    {
        ++mEpoch;
    }
    return status;
}

Status RigidWorld::TrySetColliderFilter(collision::ColliderHandle collider, collision::CollisionFilter filter) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    const Status status = ToRigidStatus(mCollision.TrySetColliderFilter(collider, filter));
    if (status == Status::Success)
    {
        ++mEpoch;
    }
    return status;
}

Status RigidWorld::GetSensorOverlaps(collision::ColliderHandle sensor,
                                     foundation::BorrowedView<SensorOverlap> overlaps,
                                     SensorReadResult& outResult) const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (overlaps.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    collision::ColliderDescription description;
    const collision::Status status = mCollision.TryGetCollider(sensor, description);
    if (status != collision::Status::Success)
    {
        return ToRigidStatus(status);
    }
    if (description.Participation.IsSensor == false)
    {
        return Status::InvalidArgument;
    }
    usize first = 0;
    while (first < mSensorPairCount && IsBefore(mSensorPairs[first].Sensor, sensor) == true)
    {
        ++first;
    }
    usize end = first;
    while (end < mSensorPairCount && mSensorPairs[end].Sensor == sensor)
    {
        ++end;
    }
    const usize count = end - first;
    outResult =
    {
        .Tick = mNextTick > 0 ? mNextTick - 1 : 0,
        .RequiredCount = count,
        .HasCompletedTick = mNextTick > 0,
    };
    if (overlaps.GetSize() < count)
    {
        return Status::CapacityExceeded;
    }
    for (usize index = 0; index < count; ++index)
    {
        overlaps[index] = mSensorPairs[first + index];
    }
    return Status::Success;
}

Status RigidWorld::GetSensorEvents(foundation::BorrowedView<SensorEvent> events,
                                   SensorReadResult& outResult) const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (events.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    outResult =
    {
        .Tick = mNextTick > 0 ? mNextTick - 1 : 0,
        .RequiredCount = mSensorEventCount,
        .HasCompletedTick = mNextTick > 0,
    };
    if (events.GetSize() < mSensorEventCount)
    {
        return Status::CapacityExceeded;
    }
    for (usize index = 0; index < mSensorEventCount; ++index)
    {
        events[index] = mSensorEvents[index];
    }
    return Status::Success;
}
} // namespace ludus::physics::rigid
