#include <ludus/gameplay/world/follow_waypoint_action.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/world/entity_registry.h>

namespace ludus::gameplay::world
{
using namespace foundation;
using namespace foundation::math;

FollowWaypointAction::FollowWaypointAction(ActionWakeIndex& inoutIndex, usize slot) noexcept
    : mIndex(inoutIndex), mSlot(slot)
{
}

FollowWaypointAction::~FollowWaypointAction() noexcept
{
    Reset();
}

Status FollowWaypointAction::Prepare(const EntityRegistry& registry,
                                     const FollowWaypointRoute& route,
                                     uint64 firstTick) noexcept
{
    if (route.Waypoints.IsValid() == false || route.Waypoints.IsEmpty() == true ||
        IsFinite(route.ArrivalDistance) == false || route.ArrivalDistance <= 0.0 || route.BlockedTickLimit == 0)
    {
        return Status::InvalidConfiguration;
    }
    if (route.Waypoints.GetSize() > MAX_FOLLOW_WAYPOINT_COUNT)
    {
        return Status::CapacityExceeded;
    }
    if (registry.IsActive(route.Agent) == false || registry.IsActive(route.Route) == false ||
        registry.IsActive(route.Arrival) == false)
    {
        return Status::InvalidEntity;
    }
    for (const FollowWaypoint& waypoint : route.Waypoints)
    {
        if (registry.IsActive(waypoint.Waypoint) == false)
        {
            return Status::InvalidEntity;
        }
        if (IsFinite(waypoint.PositionWorld) == false)
        {
            return Status::InvalidConfiguration;
        }
    }

    ActionWaitTicket wait;
    const Status status = mProgress.Outcome == FollowWaypointOutcome::Following
                              ? mIndex.Reschedule(mWait, firstTick, false, wait)
                              : mIndex.Schedule(mSlot, firstTick, false, wait);
    if (status != Status::Success)
    {
        return status;
    }

    mWaypointCount = route.Waypoints.GetSize();
    for (usize i = 0; i < mWaypointCount; ++i)
    {
        mWaypoints[i] = route.Waypoints[i];
    }
    mProgress =
    {
        .Run = wait,
        .Agent = route.Agent,
        .Route = route.Route,
        .Arrival = route.Arrival,
        .Waypoint = mWaypoints[0].Waypoint,
        .Outcome = FollowWaypointOutcome::Following,
    };
    mWait = wait;
    mNextTick = firstTick;
    mArrivalDistance = route.ArrivalDistance;
    mBlockedTickLimit = route.BlockedTickLimit;
    mBlockedTicks = 0;
    mHasCompletion = false;
    return Status::Success;
}

bool FollowWaypointAction::Dispatch(const EntityRegistry& registry,
                                    const ActionWake& wake,
                                    MoveToFollowWaypoint moveOrNull,
                                    void* contextOrNull) noexcept
{
    if (mProgress.Outcome != FollowWaypointOutcome::Following || wake.Ticket != mWait || wake.Tick != mNextTick ||
        mIndex.Consume(wake.Ticket) == false)
    {
        return false;
    }
    const EntityId invalid = findInvalidReference(registry);
    if (invalid != EntityId{})
    {
        finish(FollowWaypointOutcome::Failed, Status::InvalidEntity, invalid);
        return true;
    }
    if (moveOrNull == nullptr)
    {
        finish(FollowWaypointOutcome::Failed, Status::InvalidConfiguration);
        return true;
    }
    const FollowWaypointIntent intent
    {
        .Run = mProgress.Run,
        .Agent = mProgress.Agent,
        .Route = mProgress.Route,
        .Target = mWaypoints[mProgress.WaypointIndex],
        .Tick = mNextTick,
        .ArrivalDistance = mArrivalDistance,
    };
    const FollowWaypointMotion motion = moveOrNull(contextOrNull, intent);
    if (motion.Diagnostic != Status::Success || IsFinite(motion.PositionWorld) == false)
    {
        finish(FollowWaypointOutcome::Failed,
               motion.Diagnostic == Status::Success ? Status::InvalidConfiguration : motion.Diagnostic);
        return true;
    }

    const Vector3d differenceWorld = motion.PositionWorld - intent.Target.PositionWorld;
    // Normalize before squaring to support finite radii and coordinate differences of very different magnitudes.
    const Vector3d scaled{differenceWorld.X / mArrivalDistance,
                          differenceWorld.Y / mArrivalDistance,
                          differenceWorld.Z / mArrivalDistance};
    if (LengthSquared(scaled) <= 1.0)
    {
        const usize nextIndex = mProgress.WaypointIndex + 1;
        if (nextIndex == mWaypointCount)
        {
            finish(FollowWaypointOutcome::Arrived);
            return true;
        }
        mProgress.WaypointIndex = nextIndex;
        mProgress.Waypoint = mWaypoints[nextIndex].Waypoint;
        mBlockedTicks = 0;
    }
    else
    {
        mBlockedTicks = motion.IsObstructed == true ? mBlockedTicks + 1 : 0;
        if (mBlockedTicks == mBlockedTickLimit)
        {
            finish(FollowWaypointOutcome::Blocked);
            return true;
        }
    }

    if (TryAdd(mNextTick, uint64{1}, mNextTick) == false)
    {
        finish(FollowWaypointOutcome::Failed, Status::IdentityExhausted);
        return true;
    }
    const Status status = mIndex.Schedule(mSlot, mNextTick, false, mWait);
    if (status != Status::Success)
    {
        finish(FollowWaypointOutcome::Failed, status);
    }
    return true;
}

bool FollowWaypointAction::Cancel(ActionWaitTicket run) noexcept
{
    if (mProgress.Outcome != FollowWaypointOutcome::Following || run != mProgress.Run)
    {
        return false;
    }
    static_cast<void>(mIndex.Cancel(mWait));
    finish(FollowWaypointOutcome::Cancelled);
    return true;
}

void FollowWaypointAction::Reset() noexcept
{
    static_cast<void>(mIndex.Cancel(mWait));
    mWait = {};
    mProgress = {};
    mHasCompletion = false;
}

FollowWaypointProgress FollowWaypointAction::GetProgress() const noexcept
{
    return mProgress;
}

bool FollowWaypointAction::TakeCompletion(const EntityRegistry& registry, FollowWaypointProgress& outProgress) noexcept
{
    if (mHasCompletion == false)
    {
        return false;
    }
    if (mProgress.Outcome == FollowWaypointOutcome::Arrived)
    {
        const EntityId invalid = findInvalidReference(registry);
        if (invalid != EntityId{})
        {
            finish(FollowWaypointOutcome::Failed, Status::InvalidEntity, invalid);
        }
    }
    outProgress = mProgress;
    mHasCompletion = false;
    return true;
}

EntityId FollowWaypointAction::findInvalidReference(const EntityRegistry& registry) const noexcept
{
    constexpr usize REFERENCE_COUNT = 4;
    const StaticArray<EntityId, REFERENCE_COUNT> references{
        mProgress.Agent,
        mProgress.Route,
        mProgress.Arrival,
        mProgress.Waypoint,
    };
    for (const EntityId reference : references)
    {
        if (registry.IsActive(reference) == false)
        {
            return reference;
        }
    }
    return {};
}

void FollowWaypointAction::finish(FollowWaypointOutcome outcome, Status diagnostic, EntityId invalid) noexcept
{
    mWait = {};
    mProgress.Outcome = outcome;
    mProgress.Diagnostic = diagnostic;
    mProgress.InvalidReference = invalid;
    mHasCompletion = true;
}
} // namespace ludus::gameplay::world
