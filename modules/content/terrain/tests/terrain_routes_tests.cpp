// Route contracts over one valley with a ridge and a river: three connected destinations, switchbacks, rejected
// splines with reasons, alternatives for impossible routes, proposals that keep authored parts, and results that do
// not depend on input order. An independent reference checks small networks. See
// docs/modules/content/terrain.md#roads-and-trails.

#include "terrain_route_reference.h"

#include <ludus/content/terrain/terrain_routes.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::content::terrain;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
using ludus::foundation::core::float64;
using ludus::foundation::math::Vector2;
using ludus::foundation::math::Vector3;
namespace math = ludus::foundation::math;

namespace
{
constexpr float32 TOLERANCE = 1.0e-3F;
constexpr uint32 STATES = DEFAULT_TERRAIN_ROUTE_SEARCH_STATES;
constexpr uint32 WEST = 1;
constexpr uint32 NORTH = 2;
constexpr uint32 SOUTH = 3;
constexpr uint32 FIRST_FREE = 10;

/// Owned fields behind a scene.
struct Land final
{
    TerrainFieldGrid Grid;
    Array<float32> Elevation;
    Array<float32> Water;
    Array<TerrainRouteClass> Classes;
    Array<TerrainProtectedArea> Areas;

    [[nodiscard]] TerrainRouteScene GetScene() const
    {
        return
        {
            .Grid = Grid,
            .ElevationMetres = Elevation,
            .WaterSurfaceMetres = Water,
            .Classes = Classes,
            .ProtectedAreas = Areas,
        };
    }
};

/// Owned network behind a view.
struct Plan final
{
    Array<TerrainRouteNode> Nodes;
    Array<TerrainRouteEdge> Edges;
    Array<Vector2> Waypoints;

    [[nodiscard]] TerrainRouteNetworkView GetView() const
    {
        return { .Nodes = Nodes, .Edges = Edges, .WaypointsMetres = Waypoints };
    }
    void AddAnchor(uint32 id, Vector2 position)
    {
        Nodes.Add({ .Id = id, .PositionMetres = position });
    }
    void AddEdge(uint32 id, uint32 from, uint32 to)
    {
        Edges.Add({ .Id = id, .FromNode = from, .ToNode = to });
    }
};

template <typename HeightFunction>
[[nodiscard]] Land MakeLand(uint32 columns, uint32 rows, float32 spacing, HeightFunction getHeight)
{
    Land land;
    land.Grid = { .Columns = columns, .Rows = rows, .SpacingXMetres = spacing, .SpacingZMetres = spacing };
    for (uint32 row = 0; row < rows; ++row)
    {
        for (uint32 column = 0; column < columns; ++column)
        {
            land.Elevation.Add(getHeight(static_cast<float32>(column) * spacing, static_cast<float32>(row) * spacing));
        }
    }
    return land;
}

/// Flood everything below a level.
void AddWater(Land& inoutLand, float32 level)
{
    inoutLand.Water.Clear();
    for (const float32 height : inoutLand.Elevation)
    {
        inoutLand.Water.Add(math::Max(height, level));
    }
}

constexpr float32 RIDGE_X = 48;
constexpr float32 RIVER_X = 96;
constexpr float32 WATER_LEVEL = -1;

/// 128 m of plain. A 9 m ridge runs north to south with a pass in the middle and a river
/// east of it.
[[nodiscard]] Land MakeRidgeAndRiver()
{
    Land land = MakeLand(33, 33, 4, [](float32 x, float32 z) -> float32 {
        const float32 crest = 3.0F + (math::Abs(z - 64.0F) * 0.1F);
        const float32 ridge = crest * math::Max(1.0F - (math::Abs(x - RIDGE_X) / 32.0F), 0.0F);
        const float32 river = math::Abs(x - RIVER_X) < 5 ? -3.0F : 0.0F;
        return ridge + river;
    });
    AddWater(land, WATER_LEVEL);
    land.Classes.Add(MakeTerrainRoadClass());
    return land;
}

/// One destination west of the ridge and two east of the river.
[[nodiscard]] Plan MakeThreeDestinations()
{
    Plan plan;
    plan.AddAnchor(WEST, {8, 64});
    plan.AddAnchor(NORTH, {120, 24});
    plan.AddAnchor(SOUTH, {120, 104});
    return plan;
}

[[nodiscard]] Land MakeFlat(uint32 columns, uint32 rows, float32 spacing)
{
    Land land = MakeLand(columns, rows, spacing, [](float32 /*x*/, float32 /*z*/) -> float32 { return 0; });
    land.Classes.Add(MakeTerrainRoadClass());
    return land;
}

[[nodiscard]] TerrainRoutes Solve(const Land& land, const Plan& plan, uint32 states = STATES)
{
    TerrainRoutes routes;
    REQUIRE(TryRouteTerrainNetwork(land.GetScene(), plan.GetView(), states, routes) == TerrainRouteStatus::Success);
    return routes;
}

[[nodiscard]] Plan Propose(const Land& land, const Plan& plan, uint32 firstId = FIRST_FREE)
{
    TerrainRouteNetwork network;
    REQUIRE(TryProposeTerrainRouteNetwork(land.GetScene(), plan.GetView(), { .FirstId = firstId }, network) ==
            TerrainRouteStatus::Success);
    CHECK(network.NextId >= firstId);
    Plan proposed;
    proposed.Nodes = ludus::foundation::Move(network.Nodes);
    proposed.Edges = ludus::foundation::Move(network.Edges);
    proposed.Waypoints = ludus::foundation::Move(network.WaypointsMetres);
    return proposed;
}

[[nodiscard]] const TerrainRoute& FindRoute(const TerrainRoutes& routes, uint32 edge)
{
    for (const TerrainRoute& route : routes.Routes)
    {
        if (route.Edge == edge)
        {
            return route;
        }
    }
    FAIL("missing route");
    return routes.Routes[0];
}

[[nodiscard]] const TerrainRouteFinding*
FindRule(const Array<TerrainRouteFinding>& findings, uint32 first, uint32 count, TerrainRouteRule rule)
{
    for (uint32 index = first; index < first + count; ++index)
    {
        if (findings[index].Rule == rule)
        {
            return &findings[index];
        }
    }
    return nullptr;
}

[[nodiscard]] bool AreEqual(const TerrainRouteFinding& a, const TerrainRouteFinding& b)
{
    return a.Rule == b.Rule && a.Value == b.Value && a.Limit == b.Limit && a.Area == b.Area &&
           a.FromMetres.X == b.FromMetres.X && a.FromMetres.Y == b.FromMetres.Y && a.ToMetres.X == b.ToMetres.X &&
           a.ToMetres.Y == b.ToMetres.Y && a.LengthMetres == b.LengthMetres;
}

/// Whether two solves produced the same line and estimates for one edge.
[[nodiscard]] bool IsSameRoute(const TerrainRoutes& first, const TerrainRoutes& second, uint32 edge)
{
    const TerrainRoute& a = FindRoute(first, edge);
    const TerrainRoute& b = FindRoute(second, edge);
    bool isSame = a.Status == b.Status && a.PointCount == b.PointCount && a.CrossingCount == b.CrossingCount &&
                  a.CostMetres == b.CostMetres && a.LengthMetres == b.LengthMetres &&
                  a.SearchStates == b.SearchStates && a.ViolationCount == b.ViolationCount &&
                  a.AlternativeCount == b.AlternativeCount && AreEqual(a.Direct, b.Direct) == true;
    for (uint32 point = 0; isSame == true && point < a.PointCount; ++point)
    {
        const Vector3 from = first.PointsMetres[a.FirstPoint + point];
        const Vector3 to = second.PointsMetres[b.FirstPoint + point];
        isSame = from.X == to.X && from.Y == to.Y && from.Z == to.Z &&
                 first.PointFlags[a.FirstPoint + point] == second.PointFlags[b.FirstPoint + point];
    }
    for (uint32 index = 0; isSame == true && index < a.AlternativeCount; ++index)
    {
        isSame =
            AreEqual(first.Alternatives[a.FirstAlternative + index], second.Alternatives[b.FirstAlternative + index]);
    }
    return isSame;
}

[[nodiscard]] bool IsSamePlan(const Plan& a, const Plan& b)
{
    if (a.Nodes.GetSize() != b.Nodes.GetSize() || a.Edges.GetSize() != b.Edges.GetSize())
    {
        return false;
    }
    bool isSame = true;
    for (usize index = 0; index < a.Nodes.GetSize(); ++index)
    {
        isSame = isSame == true && a.Nodes[index].Id == b.Nodes[index].Id &&
                 a.Nodes[index].PositionMetres.X == b.Nodes[index].PositionMetres.X &&
                 a.Nodes[index].PositionMetres.Y == b.Nodes[index].PositionMetres.Y;
    }
    for (usize index = 0; index < a.Edges.GetSize(); ++index)
    {
        isSame = isSame == true && a.Edges[index].Id == b.Edges[index].Id &&
                 a.Edges[index].FromNode == b.Edges[index].FromNode && a.Edges[index].ToNode == b.Edges[index].ToNode;
    }
    return isSame;
}

/// Reverse the arrays without changing what they mean.
[[nodiscard]] Plan ReverseInputs(const Plan& plan)
{
    Plan reversed;
    for (usize index = plan.Nodes.GetSize(); index > 0; --index)
    {
        reversed.Nodes.Add(plan.Nodes[index - 1]);
    }
    for (usize index = plan.Edges.GetSize(); index > 0; --index)
    {
        reversed.Edges.Add(plan.Edges[index - 1]);
    }
    for (const Vector2 waypoint : plan.Waypoints)
    {
        reversed.Waypoints.Add(waypoint);
    }
    return reversed;
}
} // namespace

TEST_CASE("A proposal connects three destinations over a ridge and a river", "[terrain][routes]")
{
    const Land land = MakeRidgeAndRiver();
    const Plan plan = Propose(land, MakeThreeDestinations());
    const TerrainRoutes routes = Solve(land, plan);
    const TerrainRouteClass& road = land.Classes[0];

    CHECK(routes.Summary.UnresolvedEdges == 0);
    CHECK(routes.Summary.Components == 1);
    // The river separates west from east until a bridge is built.
    CHECK(routes.Summary.ComponentsWithoutCrossings > 1);
    REQUIRE(routes.Crossings.GetSize() >= 1);
    CHECK(routes.Crossings[0].Kind == TerrainCrossingPolicy::Bridge);
    CHECK(routes.Crossings[0].SpanMetres >= 8);
    CHECK(routes.Crossings[0].SpanMetres <= road.MaximumSpanMetres);
    CHECK(routes.Crossings[0].MaximumDepthMetres == 2);
    CHECK((routes.PointFlags[routes.Crossings[0].FirstPoint] & TERRAIN_ROUTE_POINT_CROSSING) != 0);

    float32 cost = 0;
    for (const TerrainRoute& route : routes.Routes)
    {
        CHECK(route.MaximumGrade <= road.MaximumGrade);
        CHECK(route.LengthMetres >= route.StraightMetres - TOLERANCE);
        CHECK(route.CostMetres >= route.LengthMetres);
        cost += route.CostMetres;
    }
    // The first anchor keeps its ID and place.
    REQUIRE(plan.Nodes.GetSize() >= 3);
    CHECK(plan.Nodes[0].Id == WEST);
    CHECK(plan.Nodes[0].PositionMetres.X == 8);

    // Sharing the bridge costs less than a road from the west to each destination.
    Plan separate = MakeThreeDestinations();
    separate.AddEdge(FIRST_FREE, WEST, NORTH);
    separate.AddEdge(FIRST_FREE + 1, WEST, SOUTH);
    const TerrainRoutes direct = Solve(land, separate);
    CHECK(direct.Summary.UnresolvedEdges == 0);
    CHECK(cost < direct.Routes[0].CostMetres + direct.Routes[1].CostMetres);
}

TEST_CASE("Each route follows its class", "[terrain][routes]")
{
    Land land = MakeRidgeAndRiver();
    Plan plan = MakeThreeDestinations();
    plan.AddEdge(FIRST_FREE, WEST, NORTH);
    const TerrainRoutes road = Solve(land, plan);
    REQUIRE(road.Routes[0].Status == TerrainRouteEdgeStatus::Routed);

    SECTION("A steeper limit shortens the way over the ridge")
    {
        land.Classes[0].MaximumGrade = 0.6F;
        land.Classes[0].ClimbCost = 0;
        const TerrainRoutes steep = Solve(land, plan);
        CHECK(steep.Routes[0].LengthMetres < road.Routes[0].LengthMetres);
        CHECK(steep.Routes[0].MaximumGrade > MakeTerrainRoadClass().MaximumGrade);
    }
    SECTION("No crossing policy leaves the far bank out of reach and names the bridge it needs")
    {
        land.Classes[0].Crossing = TerrainCrossingPolicy::None;
        const TerrainRoutes none = Solve(land, plan);
        const TerrainRoute& route = none.Routes[0];
        CHECK(route.Status == TerrainRouteEdgeStatus::NoRoute);
        CHECK(route.PointCount == 0);
        const TerrainRouteFinding* water =
            FindRule(none.Alternatives, route.FirstAlternative, route.AlternativeCount, TerrainRouteRule::Water);
        REQUIRE(water != nullptr);
        CHECK(water->Value >= 8);
        CHECK(water->LengthMetres > route.StraightMetres);
    }
    SECTION("A ford needs shallow water")
    {
        land.Classes[0].Crossing = TerrainCrossingPolicy::Ford;
        land.Classes[0].MaximumFordDepthMetres = 1;
        const TerrainRoutes deep = Solve(land, plan);
        const TerrainRoute& route = deep.Routes[0];
        CHECK(route.Status == TerrainRouteEdgeStatus::NoRoute);
        const TerrainRouteFinding* depth =
            FindRule(deep.Alternatives, route.FirstAlternative, route.AlternativeCount, TerrainRouteRule::FordDepth);
        REQUIRE(depth != nullptr);
        CHECK(depth->Value >= 2);
        CHECK(depth->Limit == 1);
        // Applying the alternative admits a route.
        land.Classes[0].MaximumFordDepthMetres = depth->Value;
        const TerrainRoutes ford = Solve(land, plan);
        CHECK(ford.Routes[0].Status == TerrainRouteEdgeStatus::Routed);
        CHECK(ford.Crossings[0].Kind == TerrainCrossingPolicy::Ford);
    }
    SECTION("A short span is reported with the span that would do")
    {
        land.Classes[0].MaximumSpanMetres = 4;
        const TerrainRoutes narrow = Solve(land, plan);
        const TerrainRoute& route = narrow.Routes[0];
        CHECK(route.Status == TerrainRouteEdgeStatus::NoRoute);
        const TerrainRouteFinding* span =
            FindRule(narrow.Alternatives, route.FirstAlternative, route.AlternativeCount, TerrainRouteRule::Span);
        REQUIRE(span != nullptr);
        land.Classes[0].MaximumSpanMetres = span->Value;
        CHECK(Solve(land, plan).Routes[0].Status == TerrainRouteEdgeStatus::Routed);
    }
    SECTION("Dearer crossings are still paid when nothing goes around")
    {
        land.Classes[0].CrossingCost = 1000;
        const TerrainRoutes dear = Solve(land, plan);
        CHECK(dear.Routes[0].CrossingCostMetres >= 1000);
        CHECK(dear.Routes[0].CrossingCount == 1);
    }
}

TEST_CASE("A steep slope takes switchbacks and explains the detour", "[terrain][routes]")
{
    // A 25 percent slope between two walls of water: too narrow to traverse at 12 percent without turning back.
    Land land = MakeLand(17, 49, 4, [](float32 x, float32 z) -> float32 {
        return x < 6 || x > 58 ? -20.0F : (math::Clamp(z - 40.0F, 0.0F, 112.0F) * 0.25F);
    });
    land.Classes.Add(MakeTerrainRoadClass());
    land.Classes[0].WidthMetres = 3;
    land.Classes[0].MinimumBendRadiusMetres = 4;
    Plan plan;
    plan.AddAnchor(1, {32, 16});
    plan.AddAnchor(2, {32, 176});
    plan.AddEdge(FIRST_FREE, 1, 2);
    const TerrainRoutes routes = Solve(land, plan);
    const TerrainRoute& route = routes.Routes[0];
    REQUIRE(route.Status == TerrainRouteEdgeStatus::Routed);
    CHECK(route.SwitchbackCount >= 2);
    CHECK(route.LengthMetres > 1.3F * route.StraightMetres);
    CHECK(route.Direct.Rule == TerrainRouteRule::Grade);
    CHECK(math::Abs(route.Direct.Value - 0.25F) < 0.01F);
    CHECK(route.Direct.Limit == land.Classes[0].MaximumGrade);
    uint32 switchbacks = 0;
    for (const uint8 flags : routes.PointFlags)
    {
        switchbacks += (flags & TERRAIN_ROUTE_POINT_SWITCHBACK) != 0 ? 1 : 0;
    }
    CHECK(switchbacks == route.SwitchbackCount);
    CHECK(math::Abs(route.ClimbMetres - route.DescentMetres - 28) < 0.01F);

    // Without earthwork no pad can be levelled. The diagnosis offers the flattest grade it found.
    land.Classes[0].MaximumEarthworkMetres = 0.6F;
    const TerrainRoutes blocked = Solve(land, plan);
    const TerrainRoute& refused = blocked.Routes[0];
    REQUIRE(refused.Status == TerrainRouteEdgeStatus::NoRoute);
    CHECK(refused.PointCount == 0);
    const TerrainRouteFinding* grade =
        FindRule(blocked.Alternatives, refused.FirstAlternative, refused.AlternativeCount, TerrainRouteRule::Grade);
    REQUIRE(grade != nullptr);
    CHECK(grade->Value > land.Classes[0].MaximumGrade);
    CHECK(grade->Value <= 0.26F);
    const TerrainRouteFinding* earthwork =
        FindRule(blocked.Alternatives, refused.FirstAlternative, refused.AlternativeCount, TerrainRouteRule::Earthwork);
    REQUIRE(earthwork != nullptr);
    Land regraded = land;
    regraded.Classes[0].MaximumGrade = grade->Value;
    CHECK(Solve(regraded, plan).Routes[0].Status == TerrainRouteEdgeStatus::Routed);
    regraded = land;
    regraded.Classes[0].MaximumEarthworkMetres = earthwork->Value;
    CHECK(Solve(regraded, plan).Routes[0].Status == TerrainRouteEdgeStatus::Routed);
}

TEST_CASE("A spline reroutes one branch and leaves the rest of the network alone", "[terrain][routes]")
{
    const Land land = MakeRidgeAndRiver();
    Plan plan = Propose(land, MakeThreeDestinations());
    REQUIRE(plan.Edges.GetSize() >= 2);
    const TerrainRoutes before = Solve(land, plan);

    // Lock a junction, then bend the branch that ends in the south through two authored waypoints.
    uint32 junction = TERRAIN_ROUTE_NONE;
    for (TerrainRouteNode& node : plan.Nodes)
    {
        if (node.Kind == TerrainRouteNodeKind::Junction)
        {
            node.IsLocked = true;
            junction = node.Id;
        }
    }
    REQUIRE(junction != TERRAIN_ROUTE_NONE);
    uint32 branch = TERRAIN_ROUTE_NONE;
    for (TerrainRouteEdge& edge : plan.Edges)
    {
        if (edge.FromNode == SOUTH || edge.ToNode == SOUTH)
        {
            branch = edge.Id;
            const TerrainRoute& old = FindRoute(before, edge.Id);
            const Vector3 start = before.PointsMetres[old.FirstPoint];
            const Vector3 end = before.PointsMetres[old.FirstPoint + old.PointCount - 1];
            const Vector2 middle{(start.X + end.X) * 0.5F, (start.Z + end.Z) * 0.5F};
            plan.Waypoints.Add({middle.X + 6, middle.Y});
            edge.WaypointCount = 1;
        }
    }
    REQUIRE(branch != TERRAIN_ROUTE_NONE);
    const TerrainRoutes after = Solve(land, plan);
    for (const TerrainRouteEdge& edge : plan.Edges)
    {
        CHECK(IsSameRoute(before, after, edge.Id) == (edge.Id != branch));
    }
    // The spline passes through the waypoint.
    const TerrainRoute& spline = FindRoute(after, branch);
    bool hasWaypoint = false;
    for (uint32 point = 0; point < spline.PointCount; ++point)
    {
        const Vector3 position = after.PointsMetres[spline.FirstPoint + point];
        hasWaypoint = hasWaypoint == true || (math::Abs(position.X - plan.Waypoints[0].X) < TOLERANCE &&
                                              math::Abs(position.Z - plan.Waypoints[0].Y) < TOLERANCE);
    }
    CHECK(hasWaypoint == true);
    CHECK(after.Summary.Components == (spline.Status == TerrainRouteEdgeStatus::Routed ? 1 : 2));

    // A new proposal keeps the junction, the branch and its waypoint, and reproduces the replaced edges' IDs.
    const Plan again = Propose(land, plan, FIRST_FREE + 20);
    CHECK(IsSamePlan(plan, again) == true);
    REQUIRE(again.Waypoints.GetSize() == 1);
    CHECK(again.Waypoints[0].X == plan.Waypoints[0].X);
    CHECK(IsSameRoute(after, Solve(land, again), branch) == true);

    // A fourth destination extends the network without touching the locked parts.
    plan.AddAnchor(FIRST_FREE + 30, {8, 120});
    const Plan extended = Propose(land, plan, FIRST_FREE + 40);
    bool hasJunction = false;
    bool hasBranch = false;
    for (const TerrainRouteNode& node : extended.Nodes)
    {
        hasJunction = hasJunction == true || (node.Id == junction && node.IsLocked == true);
    }
    for (const TerrainRouteEdge& edge : extended.Edges)
    {
        hasBranch = hasBranch == true || (edge.Id == branch && edge.WaypointCount == 1);
    }
    CHECK(hasJunction == true);
    CHECK(hasBranch == true);
    CHECK(Solve(land, extended).Summary.UnresolvedEdges == (spline.Status == TerrainRouteEdgeStatus::Routed ? 0 : 1));
}

TEST_CASE("A spline that breaks the class is rejected with its worst segments", "[terrain][routes]")
{
    Land land = MakeRidgeAndRiver();
    Plan plan = MakeThreeDestinations();
    plan.Edges.Add({ .Id = FIRST_FREE, .FromNode = WEST, .ToNode = NORTH, .FirstWaypoint = 0, .WaypointCount = 3 });
    // Over the high end of the crest, then a hairpin before the river.
    plan.Waypoints.Add({48, 16});
    plan.Waypoints.Add({80, 60});
    plan.Waypoints.Add({72, 64});
    const TerrainRoutes routes = Solve(land, plan);
    const TerrainRoute& route = routes.Routes[0];
    REQUIRE(route.Status == TerrainRouteEdgeStatus::Rejected);
    CHECK(route.PointCount > 2);
    CHECK(routes.Summary.Components == 3);
    const TerrainRouteFinding* grade =
        FindRule(routes.Violations, route.FirstViolation, route.ViolationCount, TerrainRouteRule::Grade);
    REQUIRE(grade != nullptr);
    CHECK(grade->Value > grade->Limit);
    const TerrainRouteFinding* bend =
        FindRule(routes.Violations, route.FirstViolation, route.ViolationCount, TerrainRouteRule::BendRadius);
    REQUIRE(bend != nullptr);
    CHECK(bend->Value < bend->Limit);
    CHECK(bend->Limit == land.Classes[0].MinimumBendRadiusMetres);
    // The crossing is still listed as a proposal.
    CHECK(route.CrossingCount == 1);
}

TEST_CASE("Protected areas keep routes and their width out", "[terrain][routes]")
{
    Land land = MakeFlat(33, 17, 4);
    Plan plan;
    plan.AddAnchor(1, {8, 32});
    plan.AddAnchor(2, {120, 32});
    plan.AddEdge(FIRST_FREE, 1, 2);
    CHECK(Solve(land, plan).Routes[0].LengthMetres == 112);
    CHECK(Solve(land, plan).Routes[0].Direct.Rule == TerrainRouteRule::None);

    land.Areas.Add({ .CentreMetres = {64, 32}, .RadiusMetres = 14 });
    const TerrainRoutes around = Solve(land, plan);
    REQUIRE(around.Routes[0].Status == TerrainRouteEdgeStatus::Routed);
    CHECK(around.Routes[0].LengthMetres > 112);
    CHECK(around.Routes[0].Direct.Rule == TerrainRouteRule::ProtectedArea);
    for (const Vector3 point : around.PointsMetres)
    {
        CHECK(math::Distance(Vector2{point.X, point.Z}, land.Areas[0].CentreMetres) >= 14 + 2.5F);
    }

    // A second area closes the gap. The diagnosis names one of them only when it alone would open the way.
    land.Areas.Add({ .CentreMetres = {64, 0}, .RadiusMetres = 18 });
    land.Areas.Add({ .CentreMetres = {64, 64}, .RadiusMetres = 18 });
    const TerrainRoutes closed = Solve(land, plan);
    const TerrainRoute& route = closed.Routes[0];
    CHECK(route.Status == TerrainRouteEdgeStatus::NoRoute);
    const TerrainRouteFinding* area =
        FindRule(closed.Alternatives, route.FirstAlternative, route.AlternativeCount, TerrainRouteRule::ProtectedArea);
    REQUIRE(area != nullptr);
    CHECK(area->Area == 0);

    // An end inside an area or in water is named instead of searched.
    plan.Nodes[0].PositionMetres = {64, 32};
    const TerrainRoutes inside = Solve(land, plan);
    CHECK(inside.Routes[0].Status == TerrainRouteEdgeStatus::EndBlocked);
    CHECK(inside.Routes[0].SearchStates == 0);
    REQUIRE(inside.Violations.GetSize() == 1);
    CHECK(inside.Violations[0].Rule == TerrainRouteRule::ProtectedArea);
    AddWater(land, 3);
    plan.Nodes[0].PositionMetres = {8, 32};
    const TerrainRoutes flooded = Solve(land, plan);
    CHECK(flooded.Routes[0].Status == TerrainRouteEdgeStatus::EndBlocked);
    REQUIRE(flooded.Violations.GetSize() == 1);
    CHECK(flooded.Violations[0].Rule == TerrainRouteRule::Water);
    CHECK(flooded.Violations[0].Value == 3);
}

TEST_CASE("The order of the inputs changes nothing", "[terrain][routes]")
{
    const Land land = MakeRidgeAndRiver();
    const Plan destinations = MakeThreeDestinations();
    const Plan plan = Propose(land, destinations);
    CHECK(IsSamePlan(plan, Propose(land, ReverseInputs(destinations))) == true);
    CHECK(IsSamePlan(Propose(land, plan, FIRST_FREE + 20), Propose(land, ReverseInputs(plan), FIRST_FREE + 20)) ==
          true);
    const TerrainRoutes routes = Solve(land, plan);
    const TerrainRoutes reversed = Solve(land, ReverseInputs(plan));
    REQUIRE(routes.Routes.GetSize() == reversed.Routes.GetSize());
    for (const TerrainRoute& route : routes.Routes)
    {
        CHECK(IsSameRoute(routes, reversed, route.Edge) == true);
    }

    // Swapping the ends of an edge reverses its line and nothing else.
    Plan forward = destinations;
    forward.AddEdge(FIRST_FREE, WEST, NORTH);
    Plan backward = destinations;
    backward.AddEdge(FIRST_FREE, NORTH, WEST);
    const TerrainRoutes there = Solve(land, forward);
    const TerrainRoutes back = Solve(land, backward);
    REQUIRE(there.PointsMetres.GetSize() == back.PointsMetres.GetSize());
    const usize last = there.PointsMetres.GetSize() - 1;
    for (usize index = 0; index <= last; ++index)
    {
        CHECK(there.PointsMetres[index].X == back.PointsMetres[last - index].X);
        CHECK(there.PointsMetres[index].Z == back.PointsMetres[last - index].Z);
    }
    REQUIRE(back.Crossings.GetSize() == there.Crossings.GetSize());
    REQUIRE(there.Crossings.GetSize() == 1);
    CHECK(there.Crossings[0].FirstPoint + 1 == last - back.Crossings[0].FirstPoint);
    CHECK(there.Routes[0].ClimbMetres == back.Routes[0].DescentMetres);
}

TEST_CASE("Equal routes resolve to one of them every time", "[terrain][routes]")
{
    // An area on the axis of a flat square: the ways around it on either side cost the same.
    Land land = MakeFlat(17, 17, 4);
    land.Areas.Add({ .CentreMetres = {32, 32}, .RadiusMetres = 8 });
    Plan plan;
    plan.AddAnchor(1, {8, 32});
    plan.AddAnchor(2, {56, 32});
    plan.AddEdge(FIRST_FREE, 1, 2);
    const TerrainRoutes first = Solve(land, plan);
    REQUIRE(first.Routes[0].Status == TerrainRouteEdgeStatus::Routed);
    CHECK(IsSameRoute(first, Solve(land, plan), FIRST_FREE) == true);
    // Forcing the other side costs exactly as much, so only the tie rule chose.
    bool isNorth = false;
    for (const Vector3 point : first.PointsMetres)
    {
        isNorth = isNorth == true || point.Z < 32;
    }
    land.Areas.Add({ .CentreMetres = {32, isNorth == true ? 16.0F : 48.0F}, .RadiusMetres = 6 });
    const TerrainRoutes second = Solve(land, plan);
    REQUIRE(second.Routes[0].Status == TerrainRouteEdgeStatus::Routed);
    CHECK(math::Abs(second.Routes[0].CostMetres - first.Routes[0].CostMetres) < TOLERANCE);
}

TEST_CASE("Searches stop at their limit and say so", "[terrain][routes]")
{
    const Land land = MakeRidgeAndRiver();
    Plan plan = MakeThreeDestinations();
    plan.AddEdge(FIRST_FREE, WEST, NORTH);
    const TerrainRoutes full = Solve(land, plan);
    REQUIRE(full.Routes[0].SearchStates > 1);
    const TerrainRoutes limited = Solve(land, plan, full.Routes[0].SearchStates - 1);
    CHECK(limited.Routes[0].Status == TerrainRouteEdgeStatus::SearchLimit);
    CHECK(limited.Routes[0].SearchStates == full.Routes[0].SearchStates - 1);
    CHECK(limited.Routes[0].AlternativeCount == 0);
    CHECK(limited.Summary.UnresolvedEdges == 1);
    CHECK(Solve(land, plan, full.Routes[0].SearchStates).Routes[0].Status == TerrainRouteEdgeStatus::Routed);
}

TEST_CASE("A proposal joins an unreachable anchor so that routing explains it", "[terrain][routes]")
{
    Land land = MakeRidgeAndRiver();
    land.Classes[0].Crossing = TerrainCrossingPolicy::None;
    const Plan plan = Propose(land, MakeThreeDestinations());
    // The two eastern anchors still get a road between them.
    REQUIRE(plan.Edges.GetSize() == 2);
    const TerrainRoutes routes = Solve(land, plan);
    CHECK(routes.Summary.UnresolvedEdges == 1);
    CHECK(routes.Summary.Components == 2);
    uint32 explained = 0;
    for (const TerrainRoute& route : routes.Routes)
    {
        explained += route.Status == TerrainRouteEdgeStatus::NoRoute && route.AlternativeCount > 0 ? 1 : 0;
    }
    CHECK(explained == 1);

    // Two anchors on one sample stay apart and are named.
    Plan twins;
    twins.AddAnchor(1, {8, 8});
    twins.AddAnchor(2, {9, 8});
    const TerrainRoutes same = Solve(land, Propose(land, twins));
    CHECK(same.Routes[0].Status == TerrainRouteEdgeStatus::EndBlocked);
    CHECK(same.Violations[0].Rule == TerrainRouteRule::SameEnds);
    CHECK(Propose(land, {}).Nodes.IsEmpty() == true);
}

TEST_CASE("An anchor on the way becomes part of the road", "[terrain][routes]")
{
    const Land land = MakeFlat(33, 9, 4);
    Plan plan;
    plan.AddAnchor(1, {8, 16});
    plan.AddAnchor(2, {120, 16});
    plan.AddAnchor(3, {64, 16});
    const Plan proposed = Propose(land, plan);
    REQUIRE(proposed.Edges.GetSize() == 2);
    CHECK(proposed.Nodes.GetSize() == 3);
    const TerrainRoutes routes = Solve(land, proposed);
    CHECK(routes.Routes[0].LengthMetres == 56);
    CHECK(routes.Routes[1].LengthMetres == 56);
}

TEST_CASE("Route points lie on ground folded along the documented diagonal", "[terrain][routes]")
{
    // The valley floor follows the (0,0)-(1,1) diagonals of docs/architecture/terrain.md, so |x - z| gives the exact
    // height between samples as well as on them. The other fold bridges every cell on the floor.
    constexpr uint32 SAMPLES = 9;
    constexpr float32 SPACING = 4;
    constexpr float32 SLOPE = 0.05F;
    Land land =
        MakeLand(SAMPLES, SAMPLES, SPACING, [](float32 x, float32 z) -> float32 { return SLOPE * math::Abs(x - z); });
    land.Classes.Add(MakeTerrainTrailClass());
    Plan plan;
    plan.AddAnchor(WEST, {2, 2});
    plan.AddAnchor(SOUTH, {30, 30});
    plan.AddEdge(FIRST_FREE, WEST, SOUTH);
    plan.Waypoints.Add({10, 10});
    plan.Waypoints.Add({19, 17});
    plan.Waypoints.Add({22, 22});
    plan.Edges[0].WaypointCount = static_cast<uint32>(plan.Waypoints.GetSize());
    const TerrainRoutes routes = Solve(land, plan);
    const TerrainRoute& route = FindRoute(routes, FIRST_FREE);
    REQUIRE(route.PointCount > plan.Waypoints.GetSize());
    uint32 betweenSamples = 0;
    for (uint32 index = 0; index < route.PointCount; ++index)
    {
        const Vector3 point = routes.PointsMetres[route.FirstPoint + index];
        CAPTURE(point.X, point.Y, point.Z);
        CHECK(math::Abs(point.Y - (SLOPE * math::Abs(point.X - point.Z))) < TOLERANCE);
        const float64 column = static_cast<float64>(point.X) / static_cast<float64>(SPACING);
        betweenSamples += column == math::Floor(column) ? 0 : 1;
    }
    CHECK(betweenSamples >= 3);
}

TEST_CASE("Routes match an independent reference on small grids", "[terrain][routes][reference]")
{
    constexpr uint32 COLUMNS = 8;
    constexpr uint32 ROWS = 7;
    constexpr uint32 CASES = 64;
    uint32 random = 12345;
    const auto next = [&random]() -> float32 {
        random = (random * 1664525U) + 1013904223U;
        return static_cast<float32>(random >> 16U) / 65536.0F;
    };
    uint32 feasible = 0;
    uint32 impossible = 0;
    uint32 crossed = 0;
    uint32 turned = 0;
    for (uint32 index = 0; index < CASES; ++index)
    {
        const float32 roughness = 0.4F + (1.6F * next());
        const float32 slope = 0.3F * next();
        Land land = MakeLand(COLUMNS, ROWS, 4, [&next, roughness, slope](float32 x, float32 /*z*/) -> float32 {
            return (roughness * next()) + (slope * x);
        });
        land.Grid.SpacingZMetres = 5;
        if (index % 2 == 0)
        {
            // A channel down the middle, cut to a random depth.
            for (uint32 row = 0; row < ROWS; ++row)
            {
                land.Elevation[(row * COLUMNS) + 4] = -0.4F - next();
            }
            AddWater(land, -0.2F);
        }
        if (index % 3 == 0)
        {
            land.Areas.Add({ .CentreMetres = {28 * next(), 30 * next()}, .RadiusMetres = 1 + (4 * next()) });
        }
        TerrainRouteClass routeClass = index % 4 < 2 ? MakeTerrainRoadClass() : MakeTerrainTrailClass();
        routeClass.WidthMetres = 2;
        routeClass.MaximumGrade = 0.1F + (0.25F * next());
        routeClass.MinimumBendRadiusMetres = 1 + (6 * next());
        routeClass.MaximumEarthworkMetres = 0.5F + next();
        routeClass.MaximumFordDepthMetres = 1;
        routeClass.MaximumSpanMetres = 24;
        land.Classes.Add(routeClass);
        const uint32 fromRow = static_cast<uint32>(next() * ROWS);
        const uint32 toRow = static_cast<uint32>(next() * ROWS);
        const uint32 from = COLUMNS * fromRow;
        const uint32 to = (COLUMNS * toRow) + COLUMNS - 1;
        Plan plan;
        plan.AddAnchor(1, {0, static_cast<float32>(fromRow) * 5});
        plan.AddAnchor(2, {28, static_cast<float32>(toRow) * 5});
        plan.AddEdge(3, 1, 2);
        const TerrainRoutes routes = Solve(land, plan);
        const TerrainRoute& route = routes.Routes[0];
        CAPTURE(index);
        if (route.Status == TerrainRouteEdgeStatus::EndBlocked)
        {
            continue;
        }
        const tests::RouteReference reference = tests::SolveRouteReference(land.GetScene(), routeClass, from, to);
        CHECK((route.Status == TerrainRouteEdgeStatus::Routed) == reference.HasRoute);
        if (route.Status == TerrainRouteEdgeStatus::Routed && reference.HasRoute == true)
        {
            CHECK(math::Abs(static_cast<float64>(route.CostMetres) - reference.CostMetres) <
                  1.0e-5 * reference.CostMetres);
        }
        feasible += reference.HasRoute == true ? 1 : 0;
        impossible += reference.HasRoute == true ? 0 : 1;
        crossed += route.CrossingCount;
        turned += route.SwitchbackCount;
    }
    // The CASES cover routes, dead ends and crossings.
    CAPTURE(feasible, impossible, crossed, turned);
    CHECK(feasible >= 32);
    CHECK(impossible >= 8);
    CHECK(crossed >= 8);
    CHECK(turned >= 4);
}

TEST_CASE("Invalid route inputs are refused and leave the result alone", "[terrain][routes]")
{
    const Land valid = MakeFlat(9, 9, 4);
    Plan network;
    network.AddAnchor(1, {4, 4});
    network.AddAnchor(2, {28, 28});
    network.AddEdge(3, 1, 2);
    TerrainRoutes routes = Solve(valid, network);
    const auto route = [&routes](const Land& land, const Plan& plan, uint32 states = STATES) -> TerrainRouteStatus {
        const TerrainRouteStatus status = TryRouteTerrainNetwork(land.GetScene(), plan.GetView(), states, routes);
        CHECK(routes.Routes.GetSize() == 1);
        return status;
    };
    Land land = valid;
    land.Grid.Columns = 1;
    CHECK(route(land, network) == TerrainRouteStatus::InvalidGrid);
    land = valid;
    land.Elevation.RemoveLast();
    CHECK(route(land, network) == TerrainRouteStatus::InvalidStorage);
    land = valid;
    land.Water.Add(0);
    CHECK(route(land, network) == TerrainRouteStatus::InvalidStorage);
    land = valid;
    const float32 large = 3.0e38F;
    land.Elevation[5] = large * large;
    CHECK(route(land, network) == TerrainRouteStatus::NonFiniteInput);
    land = valid;
    land.Classes[0].WidthMetres = 0;
    CHECK(route(land, network) == TerrainRouteStatus::InvalidArgument);
    land = valid;
    land.Classes[0].CrossingCostPerMetre = 0.5F;
    CHECK(route(land, network) == TerrainRouteStatus::InvalidArgument);
    land = valid;
    land.Areas.Add({ .CentreMetres = {0, 0}, .RadiusMetres = 0 });
    CHECK(route(land, network) == TerrainRouteStatus::InvalidArgument);
    CHECK(route(valid, network, 0) == TerrainRouteStatus::InvalidArgument);

    Plan plan = network;
    plan.Nodes[1].Id = 1;
    CHECK(route(valid, plan) == TerrainRouteStatus::InvalidArgument);
    plan = network;
    plan.Nodes[1].PositionMetres = {-1, 0};
    CHECK(route(valid, plan) == TerrainRouteStatus::InvalidArgument);
    plan = network;
    plan.Edges[0].ToNode = 9;
    CHECK(route(valid, plan) == TerrainRouteStatus::InvalidArgument);
    plan = network;
    plan.Edges[0].Id = 2;
    CHECK(route(valid, plan) == TerrainRouteStatus::InvalidArgument);
    plan = network;
    plan.Edges[0].Class = 1;
    CHECK(route(valid, plan) == TerrainRouteStatus::InvalidArgument);
    plan = network;
    plan.Edges[0].WaypointCount = 1;
    CHECK(route(valid, plan) == TerrainRouteStatus::InvalidArgument);
    plan = network;
    for (uint32 extra = 0; extra < MAX_TERRAIN_ROUTE_NODES; ++extra)
    {
        plan.AddAnchor(FIRST_FREE + extra, {4, 4});
    }
    CHECK(route(valid, plan) == TerrainRouteStatus::CapacityExceeded);

    TerrainRouteNetwork proposal;
    CHECK(TryProposeTerrainRouteNetwork(valid.GetScene(), network.GetView(), { .FirstId = 3 }, proposal) ==
          TerrainRouteStatus::InvalidArgument);
    CHECK(TryProposeTerrainRouteNetwork(valid.GetScene(), network.GetView(), { .Class = 1, .FirstId = 4 }, proposal) ==
          TerrainRouteStatus::InvalidArgument);
    CHECK(proposal.Nodes.IsEmpty() == true);
}
