#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/world/action_wake_index.h>
#include <ludus/gameplay/world/entity_registry.h>
#include <ludus/gameplay/world/follow_waypoint_action.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::gameplay::world;

struct Fixture final
{
    EntityRegistry Registry;
    ActionWakeIndex Index;
    FollowWaypointAction Action{Index, 0};
    FollowWaypoint Point{};
    FollowWaypointRoute Route{};
    usize MoveCount = 0;

    Fixture()
    {
        constexpr uint32 ENTITY_COUNT = 4;
        REQUIRE(Registry.TryInitialize(ENTITY_COUNT) == Status::Success);
        REQUIRE(Registry.TryCreate(Route.Agent) == Status::Success);
        REQUIRE(Registry.TryCreate(Route.Route) == Status::Success);
        REQUIRE(Registry.TryCreate(Route.Arrival) == Status::Success);
        REQUIRE(Registry.TryCreate(Point.Waypoint) == Status::Success);
        Point.PositionWorld = {1.0, 2.0, 0.5};
        Route.Waypoints = {&Point, 1};
        Route.ArrivalDistance = 0.5;
        Route.BlockedTickLimit = 2;
        REQUIRE(Index.TryInitialize({ .SlotCount = 1 }) == Status::Success);
    }

    static FollowWaypointMotion MoveToTarget(void* contextOrNull, const FollowWaypointIntent& intent) noexcept
    {
        if (contextOrNull == nullptr)
        {
            return { .Diagnostic = Status::InvalidConfiguration };
        }
        Fixture& fixture = *static_cast<Fixture*>(contextOrNull);
        ++fixture.MoveCount;
        return { .PositionWorld = intent.Target.PositionWorld };
    }
};

TEST_CASE("Waypoint preparation validates input without replacing a captured run on failure", "[world][agents]")
{
    Fixture fixture;
    REQUIRE(fixture.Action.Prepare(fixture.Registry, fixture.Route, 1) == Status::Success);
    const ActionWaitTicket run = fixture.Action.GetProgress().Run;
    BorrowedView<const ActionWake> wakes;
    REQUIRE(fixture.Index.Capture(1, wakes) == Status::Success);
    REQUIRE(wakes.GetSize() == 1);

    FollowWaypointRoute candidate = fixture.Route;
    candidate.Waypoints = {nullptr, 1};
    CHECK(fixture.Action.Prepare(fixture.Registry, candidate, 2) == Status::InvalidConfiguration);
    candidate.Waypoints = {};
    CHECK(fixture.Action.Prepare(fixture.Registry, candidate, 2) == Status::InvalidConfiguration);
    constexpr usize OVERSIZED_ROUTE_COUNT = MAX_FOLLOW_WAYPOINT_COUNT + 1;
    const StaticArray<FollowWaypoint, OVERSIZED_ROUTE_COUNT> oversized{};
    candidate.Waypoints = {oversized.GetData(), oversized.GetSize()};
    CHECK(fixture.Action.Prepare(fixture.Registry, candidate, 2) == Status::CapacityExceeded);
    candidate = fixture.Route;
    candidate.ArrivalDistance = 0.0;
    CHECK(fixture.Action.Prepare(fixture.Registry, candidate, 2) == Status::InvalidConfiguration);
    candidate = fixture.Route;
    candidate.Arrival = {};
    CHECK(fixture.Action.Prepare(fixture.Registry, candidate, 2) == Status::InvalidEntity);
    CHECK(fixture.Action.Prepare(fixture.Registry, fixture.Route, 1) == Status::InvalidConfiguration);

    // The published route keeps its own copy of the prepared point.
    const EntityId waypoint = fixture.Point.Waypoint;
    fixture.Point = {};
    REQUIRE(fixture.Action.Dispatch(fixture.Registry, wakes[0], Fixture::MoveToTarget, &fixture));
    CHECK(fixture.Action.Dispatch(fixture.Registry, wakes[0], Fixture::MoveToTarget, &fixture) == false);
    FollowWaypointProgress completion;
    REQUIRE(fixture.Action.TakeCompletion(fixture.Registry, completion));
    CHECK(completion.Run == run);
    CHECK(completion.Waypoint == waypoint);
    CHECK(completion.Outcome == FollowWaypointOutcome::Arrived);
    CHECK(fixture.Action.TakeCompletion(fixture.Registry, completion) == false);
    CHECK(completion.Outcome == FollowWaypointOutcome::Arrived);
    CHECK(fixture.MoveCount == 1);
}

TEST_CASE("Waypoint wakes and arrival delivery reject retired references", "[world][agents]")
{
    Fixture fixture;
    REQUIRE(fixture.Action.Prepare(fixture.Registry, fixture.Route, 1) == Status::Success);
    BorrowedView<const ActionWake> wakes;
    REQUIRE(fixture.Index.Capture(1, wakes) == Status::Success);
    REQUIRE(wakes.GetSize() == 1);

    EntityId invalid = fixture.Route.Agent;
    SECTION("Actor slot is reused before dispatch")
    {
        REQUIRE(fixture.Registry.TryRelease(invalid) == Status::Success);
        EntityId replacement;
        REQUIRE(fixture.Registry.TryCreate(replacement) == Status::Success);
        CHECK(replacement.Slot == invalid.Slot);
        CHECK(replacement.Generation != invalid.Generation);
    }
    SECTION("Route generation is retired before dispatch")
    {
        invalid = fixture.Route.Route;
        REQUIRE(fixture.Registry.TryRelease(invalid) == Status::Success);
    }
    SECTION("Waypoint generation is retired before dispatch")
    {
        invalid = fixture.Point.Waypoint;
        REQUIRE(fixture.Registry.TryRelease(invalid) == Status::Success);
    }
    SECTION("Arrival reference is retired between arrival and delivery")
    {
        invalid = fixture.Route.Arrival;
        REQUIRE(fixture.Action.Dispatch(fixture.Registry, wakes[0], Fixture::MoveToTarget, &fixture));
        CHECK(fixture.Action.GetProgress().Outcome == FollowWaypointOutcome::Arrived);
        REQUIRE(fixture.Registry.TryRelease(invalid) == Status::Success);
    }

    if (fixture.MoveCount == 0)
    {
        REQUIRE(fixture.Action.Dispatch(fixture.Registry, wakes[0], Fixture::MoveToTarget, &fixture));
        CHECK(fixture.MoveCount == 0);
    }
    FollowWaypointProgress completion;
    REQUIRE(fixture.Action.TakeCompletion(fixture.Registry, completion));
    CHECK(completion.Outcome == FollowWaypointOutcome::Failed);
    CHECK(completion.Diagnostic == Status::InvalidEntity);
    CHECK(completion.InvalidReference == invalid);
    CHECK(fixture.Action.TakeCompletion(fixture.Registry, completion) == false);
}

TEST_CASE("Waypoint replacement retires a captured wake and uses a new run identity", "[world][agents]")
{
    Fixture fixture;
    REQUIRE(fixture.Action.Prepare(fixture.Registry, fixture.Route, 1) == Status::Success);
    const ActionWaitTicket oldRun = fixture.Action.GetProgress().Run;
    BorrowedView<const ActionWake> wakes;
    REQUIRE(fixture.Index.Capture(1, wakes) == Status::Success);
    REQUIRE(wakes.GetSize() == 1);
    REQUIRE(fixture.Action.Prepare(fixture.Registry, fixture.Route, 2) == Status::Success);
    const ActionWaitTicket newRun = fixture.Action.GetProgress().Run;
    CHECK(newRun != oldRun);
    CHECK(fixture.Action.Cancel(oldRun) == false);
    CHECK(fixture.Action.Dispatch(fixture.Registry, wakes[0], Fixture::MoveToTarget, &fixture) == false);
    CHECK(fixture.MoveCount == 0);

    REQUIRE(fixture.Index.Capture(2, wakes) == Status::Success);
    REQUIRE(wakes.GetSize() == 1);
    CHECK(wakes[0].Ticket == newRun);
    REQUIRE(fixture.Action.Dispatch(fixture.Registry, wakes[0], Fixture::MoveToTarget, &fixture));
    CHECK(fixture.Action.GetProgress().Outcome == FollowWaypointOutcome::Arrived);
    fixture.Action.Reset();
    FollowWaypointProgress completion;
    CHECK(fixture.Action.TakeCompletion(fixture.Registry, completion) == false);
    CHECK(fixture.Action.GetProgress().Outcome == FollowWaypointOutcome::Idle);
}
} // namespace
