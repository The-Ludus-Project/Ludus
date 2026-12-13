#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/world/action_wake_index.h>
#include <ludus/gameplay/world/entity_id.h>
#include <ludus/gameplay/world/entity_registry.h>
#include <ludus/gameplay/world/follow_waypoint_action.h>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/collision/status.h>

namespace
{
using namespace ludus::foundation;
using namespace ludus::foundation::math;
using namespace ludus::gameplay::world;
namespace collision = ludus::physics::collision;

// The trace report reads these only in Info lines and an assertion, which release builds compile out.
[[maybe_unused]] constexpr logging::LogCategory LOG_WAYPOINT_REPLAY{"WaypointReplay"};
constexpr usize FOLLOWER_COUNT = 2;
constexpr usize ADULT = 0;
constexpr usize GIRL = 1;
constexpr usize WAYPOINT_COUNT = 3;
constexpr usize LAST_TICK = 64;
constexpr uint64 FIXED_TICKS_PER_SECOND = 60;
constexpr uint64 CANCEL_TICK = 2;
constexpr uint64 REPLACE_TICK = 5;
constexpr uint64 RESET_TICK = 7;
constexpr uint64 RETIRE_TICK = 2;
constexpr uint32 BLOCKED_TICK_LIMIT = 3;
constexpr float64 ARRIVAL_DISTANCE = 0.125;
constexpr float64 STEP_DISTANCE = 0.5;
constexpr float64 FOLLOWER_RADIUS = 0.125;
constexpr float64 LEDGE_CENTER_X = 2.0;
constexpr float64 LEDGE_HALF_WIDTH = 0.25;
constexpr float64 LEDGE_HALF_DEPTH = 0.5;
constexpr float64 CLOSE_PASSAGE_Z = 0.875;
constexpr float64 WIDE_PASSAGE_Z = 2.0;
constexpr float64 WAYPOINT_BEYOND_LEDGE_X = 4.0;
constexpr float64 REGROUP_X = 6.0;
constexpr float64 REGROUP_HALF_DEPTH = 1.0;

enum class ReplayCase : uint8
{
    AssistedLedge,
    LongTrail,
    Blocked,
    InsufficientClearance,
    Interrupted,
    RetiredRoute,
};

[[nodiscard]] constexpr bool IsBlockedRoute(ReplayCase scenario) noexcept
{
    return scenario == ReplayCase::Blocked || scenario == ReplayCase::InsufficientClearance;
}

struct Follower final
{
    EntityId Agent{};
    EntityId Arrival{};
    Vector3d PositionWorld{};
    StaticArray<FollowWaypoint, WAYPOINT_COUNT> Waypoints{};
    EntityId Route{};
    ActionWaitTicket ExpectedRun{};
    usize VisitedCount = 0;
    uint64 FirstObstructedTick = 0;
    bool HasRegrouped = false;
};

struct FollowerTick final
{
    Vector3d PositionWorld{};
    uint32 WaypointSlot = 0;
    usize VisitedCount = 0;
    uint64 RunSequence = 0;
    FollowWaypointOutcome Outcome{};
    FollowWaypointOutcome Completion{};
    bool HasRegrouped = false;
    bool operator==(const FollowerTick&) const noexcept = default;
};

using Tick = StaticArray<FollowerTick, FOLLOWER_COUNT>;
using Trace = StaticArray<Tick, LAST_TICK>;

class Replay final
{
public:
    explicit Replay(ReplayCase scenario) noexcept : mScenario(scenario)
    {
        // Two actors, two arrival roles, and up to two live authored route revisions per actor.
        constexpr uint32 ENTITY_CAPACITY = 20;
        LUDUS_REQUIRE(mRegistry.TryInitialize(ENTITY_CAPACITY) == Status::Success);
        LUDUS_REQUIRE(mIndex.TryInitialize({ .SlotCount = FOLLOWER_COUNT }) == Status::Success);

        collision::ShapeHandle ledge;
        collision::ColliderHandle collider;
        LUDUS_REQUIRE(mGeometry.TryInitialize({ .MaxShapes = 1 }) == collision::Status::Success);
        LUDUS_REQUIRE(mGeometry.TryAddPrimitive(collision::MakeBoxShape({LEDGE_HALF_WIDTH, 1.0, LEDGE_HALF_DEPTH}),
                                                ledge) == collision::Status::Success);
        LUDUS_REQUIRE(mCollision.TryInitialize(mGeometry, { .MaxColliders = 1 }) == collision::Status::Success);
        LUDUS_REQUIRE(
            mCollision.TryCreateCollider({ .Shape = ledge, .Pose = { .PositionWorld = {LEDGE_CENTER_X, 0.0, 0.0} } },
                                         collider) == collision::Status::Success);

        for (Follower& follower : mFollowers)
        {
            LUDUS_REQUIRE(mRegistry.TryCreate(follower.Agent) == Status::Success);
            LUDUS_REQUIRE(mRegistry.TryCreate(follower.Arrival) == Status::Success);
        }
        const float64 passage = scenario == ReplayCase::LongTrail ? WIDE_PASSAGE_Z : CLOSE_PASSAGE_Z;
        float64 adultPassage = scenario == ReplayCase::Blocked ? 0.0 : -passage;
        if (scenario == ReplayCase::InsufficientClearance)
        {
            // Thanks to Reddy Sambavaram, Navigation in Insomniac Engine, GDC 2011, slides 16–19
            // (https://gdcvault.com/play/1014485/Navigation-in-Insomniac). At this authored bend
            // the centerline clears the ledge by half a radius, so only the swept body should hit.
            adultPassage = -(LEDGE_HALF_DEPTH + 0.5 * FOLLOWER_RADIUS);
        }
        authorRoute(ADULT, adultPassage);
        authorRoute(GIRL, passage);
        prepare(ADULT, 1);
        prepare(GIRL, 1);
    }

    void RunTick(uint64 tick, Tick& outTick) noexcept
    {
        BorrowedView<const ActionWake> wakes;
        LUDUS_REQUIRE(mIndex.Capture(tick, wakes) == Status::Success);
        const bool isInterrupted = interruptAdult(tick);
        const bool isRouteRetired = mScenario == ReplayCase::RetiredRoute && tick == RETIRE_TICK;
        if (isRouteRetired == true)
        {
            const EntityId oldRoute = mFollowers[ADULT].Route;
            LUDUS_REQUIRE(mRegistry.TryRelease(oldRoute) == Status::Success);
            EntityId newRoute;
            LUDUS_REQUIRE(mRegistry.TryCreate(newRoute) == Status::Success);
            LUDUS_REQUIRE(newRoute.Slot == oldRoute.Slot && newRoute.Generation != oldRoute.Generation);
        }
        const Vector3d adultBeforeWorld = mFollowers[ADULT].PositionWorld;
        const Vector3d girlBeforeWorld = mFollowers[GIRL].PositionWorld;
        for (const ActionWake& wake : wakes)
        {
            const usize slot = wake.Ticket.Slot;
            LUDUS_REQUIRE(slot < FOLLOWER_COUNT);
            const bool isDispatched = getAction(slot).Dispatch(mRegistry, wake, moveFollower, this);
            LUDUS_REQUIRE(isDispatched == (slot != ADULT || isInterrupted == false));
        }
        if (isInterrupted == true || isRouteRetired == true)
        {
            LUDUS_REQUIRE(mFollowers[ADULT].PositionWorld == adultBeforeWorld);
            LUDUS_REQUIRE(mFollowers[GIRL].PositionWorld != girlBeforeWorld);
        }

        for (usize slot = 0; slot < FOLLOWER_COUNT; ++slot)
        {
            FollowWaypointAction& action = getAction(slot);
            Follower& follower = mFollowers[slot];
            FollowWaypointProgress result;
            if (action.TakeCompletion(mRegistry, result) == true)
            {
                LUDUS_REQUIRE(result.Agent == follower.Agent && result.Run == follower.ExpectedRun);
                LUDUS_REQUIRE(recordArrival(1 - slot, result) == false);
                if (result.Outcome == FollowWaypointOutcome::Arrived)
                {
                    LUDUS_REQUIRE(follower.VisitedCount == WAYPOINT_COUNT);
                    LUDUS_REQUIRE(recordArrival(slot, result));
                    LUDUS_REQUIRE(recordArrival(slot, result) == false);
                    mArrivals[slot] = result;
                }
                if (result.Outcome == FollowWaypointOutcome::Blocked)
                {
                    LUDUS_REQUIRE(slot == ADULT && IsBlockedRoute(mScenario) == true);
                    LUDUS_REQUIRE(tick == follower.FirstObstructedTick + BLOCKED_TICK_LIMIT - 1);
                    LUDUS_REQUIRE(mFollowers[GIRL].PositionWorld != girlBeforeWorld);
                }
                if (result.Outcome == FollowWaypointOutcome::Failed)
                {
                    LUDUS_REQUIRE(isRouteRetired == true && slot == ADULT &&
                                  result.Diagnostic == Status::InvalidEntity);
                    LUDUS_REQUIRE(result.InvalidReference == follower.Route);
                }
            }
            const FollowWaypointProgress progress = action.GetProgress();
            outTick[slot] =
            {
                .PositionWorld = follower.PositionWorld,
                .WaypointSlot = progress.Waypoint.Slot,
                .VisitedCount = follower.VisitedCount,
                .RunSequence = progress.Run.Sequence,
                .Outcome = progress.Outcome,
                .Completion = result.Outcome,
                .HasRegrouped = follower.HasRegrouped,
            };
        }
        if (IsBlockedRoute(mScenario) == true)
        {
            const Follower& adult = mFollowers[ADULT];
            LUDUS_REQUIRE(adult.PositionWorld.X < LEDGE_CENTER_X - LEDGE_HALF_WIDTH - FOLLOWER_RADIUS);
            if (adult.FirstObstructedTick != 0)
            {
                LUDUS_REQUIRE(adult.PositionWorld == adultBeforeWorld);
                if (mScenario == ReplayCase::InsufficientClearance)
                {
                    const float64 gap = Abs(adult.PositionWorld.Z) - LEDGE_HALF_DEPTH;
                    LUDUS_REQUIRE(adult.VisitedCount == 1 && gap > 0.0 && gap < FOLLOWER_RADIUS);
                }
            }
        }
    }

    void VerifyEnd() noexcept
    {
        LUDUS_REQUIRE(mFollowers[GIRL].HasRegrouped);
        LUDUS_REQUIRE(mFollowers[GIRL].FirstObstructedTick == 0);
        if (IsBlockedRoute(mScenario) == true)
        {
            LUDUS_REQUIRE(mAdult.GetProgress().Outcome == FollowWaypointOutcome::Blocked);
            LUDUS_REQUIRE(mFollowers[ADULT].HasRegrouped == false);
            return;
        }

        if (mScenario == ReplayCase::RetiredRoute)
        {
            LUDUS_REQUIRE(mAdult.GetProgress().Outcome == FollowWaypointOutcome::Failed);
            LUDUS_REQUIRE(mFollowers[ADULT].HasRegrouped == false);
            return;
        }

        LUDUS_REQUIRE(mFollowers[ADULT].HasRegrouped);
        LUDUS_REQUIRE(mIndex.GetScheduledCount() == 0);
        // Restart at the same destination with the same actor and route. Even while already in the
        // regroup volume, a copied arrival from the completed run cannot count for the replacement.
        prepare(ADULT, LAST_TICK + 1);
        LUDUS_REQUIRE(recordArrival(ADULT, mArrivals[ADULT]) == false);
        LUDUS_REQUIRE(recordArrival(GIRL, mArrivals[ADULT]) == false);
        LUDUS_REQUIRE(mFollowers[GIRL].HasRegrouped);
    }

private:
    // Thanks to the Dolomites Survival team for the two first-leg routes, the girl's safe ledge bypass and
    // independent regroup roles in "Milestone 5 design"
    // (https://github.com/The-Ludus-Project/Dolomites-Survival/issues/23). This headless exercise uses a compact fork
    // and a static ledge collider.
    void authorRoute(usize slot, float64 passage) noexcept
    {
        Follower& follower = mFollowers[slot];
        const float64 standingSlot = slot == ADULT ? -0.5 : 0.5;
        const StaticArray<Vector3d, WAYPOINT_COUNT> positions{
            Vector3d{1.0, 0.0, passage},
            Vector3d{WAYPOINT_BEYOND_LEDGE_X, 0.0, passage},
            Vector3d{REGROUP_X, 0.0, standingSlot},
        };
        LUDUS_REQUIRE(mRegistry.TryCreate(follower.Route) == Status::Success);
        for (usize i = 0; i < WAYPOINT_COUNT; ++i)
        {
            LUDUS_REQUIRE(mRegistry.TryCreate(follower.Waypoints[i].Waypoint) == Status::Success);
            follower.Waypoints[i].PositionWorld = positions[i];
        }
    }

    void prepare(usize slot, uint64 tick) noexcept
    {
        Follower& follower = mFollowers[slot];
        const FollowWaypointRoute route
        {
            .Agent = follower.Agent,
            .Route = follower.Route,
            .Arrival = follower.Arrival,
            .Waypoints = {follower.Waypoints.GetData(), WAYPOINT_COUNT},
            .ArrivalDistance = ARRIVAL_DISTANCE,
            .BlockedTickLimit = BLOCKED_TICK_LIMIT,
        };
        FollowWaypointAction& action = getAction(slot);
        LUDUS_REQUIRE(action.Prepare(mRegistry, route, tick) == Status::Success);
        follower.ExpectedRun = action.GetProgress().Run;
        follower.HasRegrouped = false;
        follower.VisitedCount = 0;
    }

    [[nodiscard]] bool interruptAdult(uint64 tick) noexcept
    {
        if (mScenario != ReplayCase::Interrupted)
        {
            return false;
        }
        switch (tick)
        {
            case CANCEL_TICK:
                LUDUS_REQUIRE(mAdult.Cancel(mFollowers[ADULT].ExpectedRun));
                LUDUS_REQUIRE(mAdult.GetProgress().Outcome == FollowWaypointOutcome::Cancelled);
                return true;
            case CANCEL_TICK + 1:
                prepare(ADULT, tick + 1);
                return false;
            case REPLACE_TICK: {
                const ActionWaitTicket retired = mAdult.GetProgress().Run;
                authorRoute(ADULT, -WIDE_PASSAGE_Z);
                prepare(ADULT, tick + 1);
                LUDUS_REQUIRE(mAdult.Cancel(retired) == false);
                return true;
            }
            case RESET_TICK:
                mAdult.Reset();
                LUDUS_REQUIRE(mAdult.GetProgress().Outcome == FollowWaypointOutcome::Idle);
                prepare(ADULT, tick + 1);
                return true;
            default:
                return false;
        }
    }

    [[nodiscard]] FollowWaypointAction& getAction(usize slot) noexcept
    {
        return slot == ADULT ? mAdult : mGirl;
    }

    [[nodiscard]] bool recordArrival(usize slot, const FollowWaypointProgress& result) noexcept
    {
        Follower& follower = mFollowers[slot];
        if (result.Outcome != FollowWaypointOutcome::Arrived || result.Run != follower.ExpectedRun ||
            result.Agent != follower.Agent || result.Route != follower.Route || result.Arrival != follower.Arrival ||
            follower.HasRegrouped == true || Abs(follower.PositionWorld.X - REGROUP_X) > ARRIVAL_DISTANCE ||
            Abs(follower.PositionWorld.Z) > REGROUP_HALF_DEPTH)
        {
            return false;
        }
        follower.HasRegrouped = true;
        return true;
    }

    static FollowWaypointMotion moveFollower(void* contextOrNull, const FollowWaypointIntent& intent) noexcept
    {
        LUDUS_REQUIRE(contextOrNull != nullptr);
        Replay& replay = *static_cast<Replay*>(contextOrNull);
        LUDUS_REQUIRE(intent.Run.Slot < FOLLOWER_COUNT);
        Follower& follower = replay.mFollowers[intent.Run.Slot];
        LUDUS_REQUIRE(follower.Agent == intent.Agent && follower.Route == intent.Route);
        LUDUS_REQUIRE(follower.ExpectedRun == intent.Run && follower.VisitedCount < WAYPOINT_COUNT);
        LUDUS_REQUIRE(follower.Waypoints[follower.VisitedCount].Waypoint == intent.Target.Waypoint);

        const Vector3d differenceWorld = intent.Target.PositionWorld - follower.PositionWorld;
        const float64 distance = Length(differenceWorld);
        if (distance > intent.ArrivalDistance)
        {
            const Vector3d translationWorld = differenceWorld * (Min(STEP_DISTANCE, distance) / distance);
            collision::CollisionReadView view;
            collision::WorldConvexCastResult hit;
            LUDUS_REQUIRE(replay.mCollision.TryAcquireReadView(view) == collision::Status::Success);
            LUDUS_REQUIRE(view.CastConvexClosest(
                              {
                                  .Shape = collision::MakeSphereShape(FOLLOWER_RADIUS),
                                  .PositionWorld = follower.PositionWorld,
                                  .TranslationWorld = translationWorld,
                              },
                              hit) == collision::Status::Success);
            if (hit.HasHit == true)
            {
                if (follower.FirstObstructedTick == 0)
                {
                    follower.FirstObstructedTick = intent.Tick;
                }
                return { .PositionWorld = follower.PositionWorld, .IsObstructed = true };
            }
            follower.PositionWorld = follower.PositionWorld + translationWorld;
        }

        if (Length(intent.Target.PositionWorld - follower.PositionWorld) <= intent.ArrivalDistance)
        {
            ++follower.VisitedCount;
        }
        return { .PositionWorld = follower.PositionWorld };
    }

    ReplayCase mScenario;
    EntityRegistry mRegistry;
    ActionWakeIndex mIndex;
    FollowWaypointAction mAdult{mIndex, ADULT};
    FollowWaypointAction mGirl{mIndex, GIRL};
    StaticArray<Follower, FOLLOWER_COUNT> mFollowers{};
    StaticArray<FollowWaypointProgress, FOLLOWER_COUNT> mArrivals{};
    collision::GeometryStore mGeometry;
    collision::CollisionWorld mCollision;
};

void RunReplay(ReplayCase scenario, uint64 presentationRate, Trace& outTrace) noexcept
{
    Replay replay(scenario);
    if (presentationRate == 0)
    {
        for (uint64 tick = 1; tick <= LAST_TICK; ++tick)
        {
            replay.RunTick(tick, outTrace[tick - 1]);
        }
    }
    else
    {
        uint64 completedTick = 0;
        for (uint64 frame = 1; completedTick < LAST_TICK; ++frame)
        {
            const uint64 frameTime = (frame * time::NANOSECONDS_PER_SECOND + presentationRate - 1) / presentationRate;
            const uint64 due =
                Min(frameTime * FIXED_TICKS_PER_SECOND / time::NANOSECONDS_PER_SECOND, static_cast<uint64>(LAST_TICK));
            while (completedTick < due)
            {
                replay.RunTick(completedTick + 1, outTrace[completedTick]);
                ++completedTick;
            }
        }
    }
    replay.VerifyEnd();
}
[[nodiscard, maybe_unused]] const char* DescribeOutcome(FollowWaypointOutcome outcome) noexcept
{
    switch (outcome)
    {
        case FollowWaypointOutcome::Idle:
            return "Idle";
        case FollowWaypointOutcome::Following:
            return "Following";
        case FollowWaypointOutcome::Arrived:
            return "Arrived";
        case FollowWaypointOutcome::Blocked:
            return "Blocked";
        case FollowWaypointOutcome::Cancelled:
            return "Cancelled";
        case FollowWaypointOutcome::Failed:
            return "Failed";
    }
    return "Unknown";
}

void ReportTrace([[maybe_unused]] const char* scenario, const Trace& trace) noexcept
{
    LUDUS_ASSERT(scenario != nullptr);
    Tick previous{};
    for (usize tick = 0; tick < LAST_TICK; ++tick)
    {
        for (usize slot = 0; slot < FOLLOWER_COUNT; ++slot)
        {
            const FollowerTick& current = trace[tick][slot];
            const FollowerTick& prior = previous[slot];
            if (current.RunSequence != prior.RunSequence || current.WaypointSlot != prior.WaypointSlot ||
                current.Outcome != prior.Outcome)
            {
                LUDUS_LOG_INFO(LOG_WAYPOINT_REPLAY,
                               "{} tick {} {} waypoint {} visited {} result {}",
                               scenario,
                               tick + 1,
                               slot == ADULT ? "companion" : "girl",
                               current.WaypointSlot,
                               current.VisitedCount,
                               DescribeOutcome(current.Outcome));
            }
        }
        previous = trace[tick];
    }
}
} // namespace

int main()
{
    using namespace ludus::foundation;
    constexpr usize SCENARIO_COUNT = 6;
    struct Scenario final
    {
        ReplayCase Case;
        const char* Name;
    };
    constexpr StaticArray<Scenario, SCENARIO_COUNT> SCENARIOS{
        Scenario{ReplayCase::AssistedLedge, "Ledge route"},
        Scenario{ReplayCase::LongTrail, "Long route"},
        Scenario{ReplayCase::Blocked, "Blocked route"},
        Scenario{ReplayCase::InsufficientClearance, "Insufficient clearance"},
        Scenario{ReplayCase::Interrupted, "Interrupted route"},
        Scenario{ReplayCase::RetiredRoute, "Retired route"},
    };
    constexpr usize RATE_COUNT = 3;
    constexpr uint64 SLOW_PRESENTATION = 30;
    constexpr uint64 MATCHED_PRESENTATION = 60;
    constexpr uint64 FAST_PRESENTATION = 144;
    constexpr StaticArray<uint64, RATE_COUNT> RATES{SLOW_PRESENTATION, MATCHED_PRESENTATION, FAST_PRESENTATION};
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    for (const Scenario& scenario : SCENARIOS)
    {
        Trace serial;
        RunReplay(scenario.Case, 0, serial);
        ReportTrace(scenario.Name, serial);
        for (const uint64 rate : RATES)
        {
            Trace presented;
            RunReplay(scenario.Case, rate, presented);
            for (usize tick = 0; tick < LAST_TICK; ++tick)
            {
                for (usize slot = 0; slot < FOLLOWER_COUNT; ++slot)
                {
                    LUDUS_REQUIRE(presented[tick][slot] == serial[tick][slot]);
                }
            }
        }
    }
    static_cast<void>(logging::LogSystem::Shutdown());
    return 0;
}
