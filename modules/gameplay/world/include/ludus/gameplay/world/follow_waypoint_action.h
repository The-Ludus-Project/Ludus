#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/world/action_wake_index.h>
#include <ludus/gameplay/world/entity_id.h>

namespace ludus::gameplay::world
{
class EntityRegistry;

/// Maximum authored point count in a single waypoint follow action.
inline constexpr foundation::usize MAX_FOLLOW_WAYPOINT_COUNT = 32;

/// One authored route point resolved into the current World.
struct FollowWaypoint final
{
    /// Active waypoint entity in the same registry as the agent.
    EntityId Waypoint{};
    /// Resolved target position in world-space metres.
    foundation::math::Vector3d PositionWorld{};
};

/// Inputs for one run of a native waypoint follow action.
struct FollowWaypointRoute final
{
    /// Actor whose collision mover receives the intent.
    EntityId Agent{};
    /// Active entity identifying this immutable route revision.
    EntityId Route{};
    /// Active caller-owned identity for this actor's destination or arrival role.
    EntityId Arrival{};
    /// Points in traversal order. Storage is borrowed for the duration of Prepare, which copies the sequence.
    foundation::BorrowedView<const FollowWaypoint> Waypoints;
    /// Positive finite arrival radius in world-space metres, applied to each point.
    foundation::float64 ArrivalDistance = 0.0;
    /// Consecutive obstructed fixed ticks at one waypoint required to terminate with Blocked. Must be positive.
    foundation::uint32 BlockedTickLimit = 0;
};

/// One fixed-tick request to the game-owned mover.
struct FollowWaypointIntent final
{
    /// First wait ticket of this run. Preserve all its fields when matching a result.
    ActionWaitTicket Run{};
    /// Actor to resolve and move.
    EntityId Agent{};
    /// Active route revision.
    EntityId Route{};
    /// Current waypoint identity and resolved target.
    FollowWaypoint Target{};
    /// Fixed tick on which to apply the intent.
    foundation::uint64 Tick = 0;
    /// Radius in metres. Hold the pose if already within this distance and clamp motion to the target.
    foundation::float64 ArrivalDistance = 0.0;
};

/// Synchronous result of applying one intent through the collision-aware mover.
struct FollowWaypointMotion final
{
    /// Actual collision-resolved world-space position in metres, required on Success.
    foundation::math::Vector3d PositionWorld{};
    /// Whether an obstruction prevented progress towards the target on this tick.
    bool IsObstructed = false;
    /// Success for a valid observation, including contact. Return a failure status if the mover cannot apply the
    /// intent.
    Status Diagnostic = Status::Success;
};

/// Applies an intent synchronously. The game chooses speed, collision response and the position sampled for arrival.
/// The optional context is borrowed for this call. Apply the intent only to its addressed agent and tick.
/// Keep the registry, wake index and action unchanged during the callback.
using MoveToFollowWaypoint = FollowWaypointMotion (*)(void* contextOrNull, const FollowWaypointIntent& intent) noexcept;

/// Observable state of a waypoint follow run.
enum class FollowWaypointOutcome : foundation::uint8
{
    Idle,      ///< Empty or reset action.
    Following, ///< A run is waiting for its next fixed tick.
    Arrived,   ///< The mover reached the final waypoint's arrival radius.
    Blocked,   ///< The configured consecutive obstruction budget for a waypoint elapsed.
    Cancelled, ///< The owner explicitly cancelled the run.
    Failed,    ///< A stale reference, invalid observation or scheduling failure terminated the run.
};

/// Value snapshot for inspection or one-shot terminal delivery.
struct FollowWaypointProgress final
{
    /// Run identity, or a default ticket in Idle.
    ActionWaitTicket Run{};
    /// Addressed actor from the accepted route.
    EntityId Agent{};
    /// Accepted immutable route revision.
    EntityId Route{};
    /// Caller-owned destination role. Combine with Agent and Run when handling an arrival.
    EntityId Arrival{};
    /// Target waypoint when following, or the last target when terminal.
    EntityId Waypoint{};
    /// Zero-based index of Waypoint in the accepted sequence.
    foundation::usize WaypointIndex = 0;
    /// Current or terminal state.
    FollowWaypointOutcome Outcome = FollowWaypointOutcome::Idle;
    /// Failure status for Failed, Success for ordinary state transitions.
    Status Diagnostic = Status::Success;
    /// Offending entity for an invalid registry reference detected by the action. Default otherwise.
    EntityId InvalidReference{};
};

/// Fixed-tick action that advances one ordered route through a game-owned collision mover.
/// Use on the wake index's single owner thread. Keep the index alive through destruction and reserve the slot
/// exclusively for this action. The action owns a fixed-capacity copy of the prepared route.
class FollowWaypointAction final
{
public:
    /// Bind to a stable action slot on the caller's wake index.
    FollowWaypointAction(ActionWakeIndex& inoutIndex, foundation::usize slot) noexcept;
    /// Each instance owns its action slot and waits.
    FollowWaypointAction(const FollowWaypointAction&) = delete;
    /// Each instance owns its action slot and waits.
    FollowWaypointAction& operator=(const FollowWaypointAction&) = delete;
    /// Revoke any outstanding wait and discard the run.
    ~FollowWaypointAction() noexcept;

    /// Validate, copy and schedule an authored route starting at firstTick, strictly after the last capture.
    /// InvalidConfiguration indicates malformed input or deadline, CapacityExceeded an oversized sequence,
    /// and InvalidEntity an inactive actor, route, arrival or waypoint. Other statuses come from the wake index.
    /// On success replace the prior run and retire its wait and any pending result. Failure preserves both.
    [[nodiscard]] Status
    Prepare(const EntityRegistry& registry, const FollowWaypointRoute& route, foundation::uint64 firstTick) noexcept;

    /// Accept a wake from this action's current captured batch, then apply one collision-resolved movement intent.
    /// Returns true when the wake was consumed, including when it ends in a failure. A stale or foreign wake
    /// returns false and preserves the action and mover state. A matching wake with a null mover ends in Failed.
    [[nodiscard]] bool Dispatch(const EntityRegistry& registry,
                                const ActionWake& wake,
                                MoveToFollowWaypoint moveOrNull,
                                void* contextOrNull = nullptr) noexcept;

    /// Cancel the specified currently following run and publish Cancelled. A mismatched or terminal run is preserved.
    [[nodiscard]] bool Cancel(ActionWaitTicket run) noexcept;

    /// Revoke any outstanding wait and discard the progress and undelivered completion. The slot is reusable.
    void Reset() noexcept;

    /// Read the current target and state. Handle terminal effects through TakeCompletion.
    [[nodiscard]] FollowWaypointProgress GetProgress() const noexcept;

    /// Deliver the current run's terminal result once. Revalidate references before delivering Arrived and
    /// convert it to Failed if a reference was retired before delivery. False preserves outProgress.
    [[nodiscard]] bool TakeCompletion(const EntityRegistry& registry, FollowWaypointProgress& outProgress) noexcept;

private:
    [[nodiscard]] EntityId findInvalidReference(const EntityRegistry& registry) const noexcept;
    void finish(FollowWaypointOutcome outcome, Status diagnostic = Status::Success, EntityId invalid = {}) noexcept;

    ActionWakeIndex& mIndex;
    foundation::usize mSlot;
    foundation::StaticArray<FollowWaypoint, MAX_FOLLOW_WAYPOINT_COUNT> mWaypoints{};
    FollowWaypointProgress mProgress{};
    ActionWaitTicket mWait{};
    foundation::uint64 mNextTick = 0;
    foundation::usize mWaypointCount = 0;
    foundation::float64 mArrivalDistance = 0.0;
    foundation::uint32 mBlockedTickLimit = 0;
    foundation::uint32 mBlockedTicks = 0;
    bool mHasCompletion = false;
};
} // namespace ludus::gameplay::world
