#pragma once

// Road and trail networks between authored places. A network stores nodes, edges and waypoints with caller-owned IDs.
// One operation proposes that network from anchors, another derives the centre line of every edge from the ground.
// Each edge is solved alone, so rerouting one never moves another. Contracts:
// docs/modules/content/terrain.md#roads-and-trails and docs/architecture/world-building.md#routes-and-settlements.
//
// Thanks to Éric Galin, Adrien Peytavie, Nicolas Maréchal and Éric Guérin, "Procedural Generation of Roads", Computer
// Graphics Forum 29(2), pp. 429-438, 2010 (https://doi.org/10.1111/j.1467-8659.2009.01612.x). Ludus adopts their
// anisotropic shortest path over a grid (section 3), costs with thresholds that forbid a segment (section 4), segment
// masks of coprime offsets (section 5.1), headings as part of the search state (section 5.2) and bridges as long
// straight segments (section 5.3). Ludus departs from them: bend radius is a hard limit on the length of straight legs,
// a sharper turn needs a level pad, crossings span exactly the water they meet instead of being sampled
// stochastically, and ties resolve in a fixed order. No source code is copied.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain
{
/// Version of the segment mask, turn, crossing, cost and tie rules below; store it with derived routes.
inline constexpr uint32 TERRAIN_ROUTES_LAYOUT_VERSION = 1;
/// Most samples of the ground of one solve.
inline constexpr usize MAX_TERRAIN_ROUTE_SAMPLES = usize{1} << 16U;
/// Most route classes of one solve.
inline constexpr usize MAX_TERRAIN_ROUTE_CLASSES = 4;
/// Most anchors and junctions of one network.
inline constexpr usize MAX_TERRAIN_ROUTE_NODES = 32;
/// Most edges of one network.
inline constexpr usize MAX_TERRAIN_ROUTE_EDGES = 32;
/// Most waypoints of one network, over all edges.
inline constexpr usize MAX_TERRAIN_ROUTE_WAYPOINTS = 128;
/// Most protected areas of one solve.
inline constexpr usize MAX_TERRAIN_PROTECTED_AREAS = 16;
/// Largest metric field of a route class or protected area, in metres.
inline constexpr float32 MAX_TERRAIN_ROUTE_METRES = 4096;
/// Largest authored grade, rise over run.
inline constexpr float32 MAX_TERRAIN_ROUTE_GRADE = 4;
/// Largest authored cost term.
inline constexpr float32 MAX_TERRAIN_ROUTE_COST = 1.0e6F;
/// ID meaning "none". Node and edge IDs start at one.
inline constexpr uint32 TERRAIN_ROUTE_NONE = 0;
/// Default search states one path search may settle before it stops.
inline constexpr uint32 DEFAULT_TERRAIN_ROUTE_SEARCH_STATES = 400000;

/// @brief How routes of a class may pass water.
enum class TerrainCrossingPolicy : uint8
{
    /// Never; routes stay on dry ground.
    None,
    /// Through water no deeper than MaximumFordDepthMetres.
    Ford,
    /// On a straight deck between two dry banks.
    Bridge,
};

/// @brief Rules and cost terms shared by the routes of one class. Costs are in metres of extra route.
struct TerrainRouteClass final
{
    /// Width of the level surface, in metres; finite and positive.
    float32 WidthMetres = 0;
    /// Steepest rise over run along the centre line, up to MAX_TERRAIN_ROUTE_GRADE; positive.
    float32 MaximumGrade = 0;
    /// Smallest radius of a bend, in metres; finite and nonnegative.
    float32 MinimumBendRadiusMetres = 0;
    /// Largest cut or fill anywhere across the width, in metres; finite and nonnegative.
    float32 MaximumEarthworkMetres = 0;
    /// Whether and how the class passes water.
    TerrainCrossingPolicy Crossing = TerrainCrossingPolicy::None;
    /// Longest crossing between dry banks, in metres; finite and nonnegative.
    float32 MaximumSpanMetres = 0;
    /// Deepest water of a ford, in metres; finite and nonnegative.
    float32 MaximumFordDepthMetres = 0;
    /// Cost of one metre of climb or descent.
    float32 ClimbCost = 0;
    /// Cost of one cubic metre of cut or fill.
    float32 EarthworkCost = 0;
    /// Cost of each crossing.
    float32 CrossingCost = 0;
    /// Cost of one metre of crossing, at least 1.
    float32 CrossingCostPerMetre = 1;
    /// Cost of each switchback, besides the earthwork of its pad.
    float32 SwitchbackCost = 0;
};

/// @brief A graded road for vehicles that bridges water.
[[nodiscard]] TerrainRouteClass MakeTerrainRoadClass() noexcept;

/// @brief A narrow, steeper walking trail that fords shallow water.
[[nodiscard]] TerrainRouteClass MakeTerrainTrailClass() noexcept;

/// @brief A disc no route may enter with any part of its width.
struct TerrainProtectedArea final
{
    /// Centre in metres from the grid's first sample: X along the columns, Y along the rows.
    foundation::math::Vector2 CentreMetres{};
    /// Radius in metres; finite and positive.
    float32 RadiusMetres = 0;
};

/// @brief What a node stands for.
enum class TerrainRouteNodeKind : uint8
{
    /// A place the author named. A proposal always keeps and connects it.
    Anchor,
    /// A place where routes meet. A proposal may replace it unless it is locked.
    Junction,
};

/// @brief An end of routes.
struct TerrainRouteNode final
{
    /// Caller-owned identity, unique among the network's nodes and edges; not TERRAIN_ROUTE_NONE.
    uint32 Id = TERRAIN_ROUTE_NONE;
    /// Anchor or junction.
    TerrainRouteNodeKind Kind = TerrainRouteNodeKind::Anchor;
    /// Whether a proposal must keep a junction where it is. Anchors are always kept.
    bool IsLocked = false;
    /// Position in metres from the grid's first sample. Routes start at the sample nearest to it.
    foundation::math::Vector2 PositionMetres{};
};

/// @brief A route between two nodes.
struct TerrainRouteEdge final
{
    /// Caller-owned identity, unique among the network's nodes and edges; not TERRAIN_ROUTE_NONE.
    uint32 Id = TERRAIN_ROUTE_NONE;
    /// ID of the first node.
    uint32 FromNode = TERRAIN_ROUTE_NONE;
    /// ID of the second node; differs from FromNode.
    uint32 ToNode = TERRAIN_ROUTE_NONE;
    /// Index into the classes of the solve.
    uint32 Class = 0;
    /// Whether a proposal must keep the edge. An edge with waypoints is always kept.
    bool IsLocked = false;
    /// First waypoint in TerrainRouteNetworkView::WaypointsMetres.
    uint32 FirstWaypoint = 0;
    /// Waypoints from FromNode to ToNode. With any, the route is the spline through them instead of a search.
    uint32 WaypointCount = 0;
};

/// @brief A network in any order. Views stay alive for the call.
struct TerrainRouteNetworkView final
{
    /// Up to MAX_TERRAIN_ROUTE_NODES nodes.
    foundation::BorrowedView<const TerrainRouteNode> Nodes;
    /// Up to MAX_TERRAIN_ROUTE_EDGES edges.
    foundation::BorrowedView<const TerrainRouteEdge> Edges;
    /// Up to MAX_TERRAIN_ROUTE_WAYPOINTS positions in metres from the grid's first sample.
    foundation::BorrowedView<const foundation::math::Vector2> WaypointsMetres;
};

/// @brief The accepted ground, its water and the rules of one solve. Views stay alive for the call.
struct TerrainRouteScene final
{
    /// The sample grid, at most MAX_TERRAIN_ROUTE_SAMPLES.
    TerrainFieldGrid Grid;
    /// Finite ground elevation per sample, after rivers are carved.
    foundation::BorrowedView<const float32> ElevationMetres;
    /// Water surface per sample as TerrainWaterways::WaterSurfaceMetres stores it: above the ground exactly where the
    /// sample is wet. Empty for dry terrain.
    foundation::BorrowedView<const float32> WaterSurfaceMetres;
    /// One through MAX_TERRAIN_ROUTE_CLASSES classes.
    foundation::BorrowedView<const TerrainRouteClass> Classes;
    /// Up to MAX_TERRAIN_PROTECTED_AREAS areas.
    foundation::BorrowedView<const TerrainProtectedArea> ProtectedAreas;
};

/// @brief Outcome of a route operation. Only Success writes the result.
enum class TerrainRouteStatus : uint8
{
    /// The operation finished. Single edges can still be unresolved.
    Success,
    /// The grid fails IsTerrainFieldGridValid or exceeds MAX_TERRAIN_ROUTE_SAMPLES.
    InvalidGrid,
    /// A view is invalid, or a field does not hold one value per sample.
    InvalidStorage,
    /// A class, area, node, edge or parameter violates its documented range, or an ID is repeated or unknown.
    InvalidArgument,
    /// An elevation or water level is NaN or infinite.
    NonFiniteInput,
    /// Storage could not be allocated.
    AllocationFailed,
    /// A network or proposal exceeds MAX_TERRAIN_ROUTE_NODES, MAX_TERRAIN_ROUTE_EDGES or MAX_TERRAIN_ROUTE_WAYPOINTS.
    CapacityExceeded,
};

/// @brief A rule a line can break.
enum class TerrainRouteRule : uint8
{
    /// No rule is broken.
    None,
    /// Steeper than MaximumGrade. Values are rise over run.
    Grade,
    /// Tighter than MinimumBendRadiusMetres. Values are metres.
    BendRadius,
    /// Cuts or fills more than MaximumEarthworkMetres. Values are metres.
    Earthwork,
    /// Meets water the class may not pass. The value is the needed span, or the depth at an end that lies in water.
    Water,
    /// A crossing is longer than MaximumSpanMetres. Values are metres.
    Span,
    /// A ford is deeper than MaximumFordDepthMetres. Values are metres.
    FordDepth,
    /// Ground or water stands above a bridge's straight deck. The value is its height above the deck in metres.
    Clearance,
    /// Enters a protected area. Area names it.
    ProtectedArea,
    /// Both ends lie on one sample of the ground.
    SameEnds,
};

/// @brief One broken rule, or one change of a rule that would admit a route. The change named by Water is a bridge.
struct TerrainRouteFinding final
{
    /// The rule.
    TerrainRouteRule Rule = TerrainRouteRule::None;
    /// The measured value, or the limit that would admit a route.
    float32 Value = 0;
    /// The limit of the class.
    float32 Limit = 0;
    /// Index into TerrainRouteScene::ProtectedAreas for ProtectedArea.
    uint32 Area = 0;
    /// Start of the segment that breaks or needs the rule, in metres from the grid's first sample. A changed bend
    /// radius names both ends of the route.
    foundation::math::Vector2 FromMetres{};
    /// End of that segment.
    foundation::math::Vector2 ToMetres{};
    /// Length of the route the change would admit, in metres; zero for a broken rule.
    float32 LengthMetres = 0;
};

/// @brief How one edge ended.
enum class TerrainRouteEdgeStatus : uint8
{
    /// The route keeps every rule. Its crossings are still unverified.
    Routed,
    /// The spline through the authored waypoints breaks the listed rules. Its points are still written.
    Rejected,
    /// An end lies in water, in a protected area or on the other end.
    EndBlocked,
    /// The search tried every path of its lattice and none keeps the rules. A finer grid or a relaxed rule can differ.
    NoRoute,
    /// The search reached its state limit first, so a route may exist.
    SearchLimit,
};

/// Point flag: a crossing starts here and ends at the next point.
inline constexpr uint8 TERRAIN_ROUTE_POINT_CROSSING = 1;
/// Point flag: a switchback turns here on a level pad.
inline constexpr uint8 TERRAIN_ROUTE_POINT_SWITCHBACK = 2;

/// @brief A proposed crossing. It is a line over water that nothing has built or tested.
struct TerrainRouteCrossing final
{
    /// Edge the crossing belongs to.
    uint32 Edge = TERRAIN_ROUTE_NONE;
    /// Index of its first bank in PointsMetres; the next point is the other bank.
    uint32 FirstPoint = 0;
    /// Ford or Bridge.
    TerrainCrossingPolicy Kind = TerrainCrossingPolicy::Bridge;
    /// Horizontal distance between the banks, in metres.
    float32 SpanMetres = 0;
    /// Deepest water below it, in metres.
    float32 MaximumDepthMetres = 0;
};

/// @brief The derived route of one edge.
struct TerrainRoute final
{
    /// ID of the edge.
    uint32 Edge = TERRAIN_ROUTE_NONE;
    /// How it ended.
    TerrainRouteEdgeStatus Status = TerrainRouteEdgeStatus::NoRoute;
    /// First point in PointsMetres. Points run from FromNode to ToNode.
    uint32 FirstPoint = 0;
    /// Points of the centre line; zero without a route.
    uint32 PointCount = 0;
    /// First entry in Crossings.
    uint32 FirstCrossing = 0;
    /// Crossings of this route.
    uint32 CrossingCount = 0;
    /// First entry in Violations.
    uint32 FirstViolation = 0;
    /// The rules a Rejected or EndBlocked edge breaks, one entry per rule with its worst segment, ordered along the
    /// route from the node with the lower ID.
    uint32 ViolationCount = 0;
    /// First entry in Alternatives.
    uint32 FirstAlternative = 0;
    /// Single changes that would each admit a route for a NoRoute edge. None means no single change does.
    uint32 AlternativeCount = 0;
    /// Rule that the straight line between the ends of a searched edge breaks first, which explains a detour. None
    /// when the line would do or the route is straight.
    TerrainRouteFinding Direct;
    /// Horizontal length in metres.
    float32 LengthMetres = 0;
    /// Horizontal distance between the ends in metres.
    float32 StraightMetres = 0;
    /// Total climb from FromNode to ToNode in metres.
    float32 ClimbMetres = 0;
    /// Total descent from FromNode to ToNode in metres.
    float32 DescentMetres = 0;
    /// Steepest rise over run.
    float32 MaximumGrade = 0;
    /// Estimated cut over the width, in cubic metres.
    float32 CutCubicMetres = 0;
    /// Estimated fill over the width, in cubic metres.
    float32 FillCubicMetres = 0;
    /// Share of CostMetres that crossings cause.
    float32 CrossingCostMetres = 0;
    /// Cost the search minimised, in metres of level route.
    float32 CostMetres = 0;
    /// Switchbacks along the route.
    uint32 SwitchbackCount = 0;
    /// Search states settled, including those spent on alternatives.
    uint32 SearchStates = 0;
};

/// @brief Counts of one solve.
struct TerrainRouteSummary final
{
    /// Edges that are not Routed.
    uint32 UnresolvedEdges = 0;
    /// Groups of nodes joined by Routed edges; one means the whole network connects if its crossings are built.
    uint32 Components = 0;
    /// Groups of nodes joined by Routed edges without a crossing.
    uint32 ComponentsWithoutCrossings = 0;
    /// Search states settled over all edges.
    uint64 SearchStates = 0;
};

/// @brief Owned result of one solve.
struct TerrainRoutes final
{
    /// One route per edge, in ascending order of edge ID.
    foundation::Array<TerrainRoute> Routes;
    /// Centre lines in metres from the grid's first sample: X along the columns, Y up, Z along the rows.
    foundation::Array<foundation::math::Vector3> PointsMetres;
    /// TERRAIN_ROUTE_POINT_* flags, one per point.
    foundation::Array<uint8> PointFlags;
    /// Proposed crossings in the order of Routes.
    foundation::Array<TerrainRouteCrossing> Crossings;
    /// Broken rules in the order of Routes.
    foundation::Array<TerrainRouteFinding> Violations;
    /// Admitting changes in the order of Routes.
    foundation::Array<TerrainRouteFinding> Alternatives;
    /// Counts of the solve.
    TerrainRouteSummary Summary;
};

/// @brief Whether every field of a class lies in its documented range.
[[nodiscard]] bool IsTerrainRouteClassValid(const TerrainRouteClass& routeClass) noexcept;

/// @brief Sample nearest to a position inside the grid; halves round towards larger indices.
/// @param grid A valid grid.
/// @param positionMetres Position in metres from the grid's first sample, clamped to the grid.
[[nodiscard]] uint32 FindNearestTerrainSample(const TerrainFieldGrid& grid,
                                              foundation::math::Vector2 positionMetres) noexcept;

/// @brief Derive the centre line, estimates and problems of every edge.
///
/// An edge without waypoints takes the cheapest path of straight legs between ground samples. Its legs follow 48
/// headings: every offset of at most four samples per axis that is not a multiple of a shorter one. Each step is
/// graded straight between the ground at its ends.
///
/// - A bend turns at most 45 degrees. Legs between bends are at least 2 R tan(22.5 degrees) long, and first and last
///   legs at least half that, so an arc of the minimum radius R fits every bend.
/// - A sharper turn, up to 160 degrees, is a switchback. The ground within R plus half the width must be dry,
///   unprotected and within MaximumEarthworkMetres of the turn's height.
/// - Water starts a crossing, which runs straight to the first dry bank along the same heading.
///
/// An edge with waypoints is the centripetal Catmull-Rom spline through them and is only checked, never moved. Its
/// points follow the ground at most two samples apart, and it has no switchbacks.
///
/// Rules apply along each edge. Nothing limits the angle between two edges at a node.
///
/// Every edge is solved alone from its lower node ID to its higher one, and ties resolve by sample and heading. The
/// result therefore does not depend on the order of the nodes and edges, and an edit of one edge leaves the others
/// unchanged.
/// The search is complete on its lattice up to maximumSearchStates; it does not explore other headings or positions.
/// @param scene Ground, water, classes and protected areas.
/// @param network The network to route.
/// @param maximumSearchStates Positive number of states each path search may settle. A NoRoute edge runs further
/// searches with the same limit to find alternatives.
/// @param outRoutes Replaced only on Success.
[[nodiscard]] TerrainRouteStatus TryRouteTerrainNetwork(const TerrainRouteScene& scene,
                                                        const TerrainRouteNetworkView& network,
                                                        uint32 maximumSearchStates,
                                                        TerrainRoutes& outRoutes) noexcept;

/// @brief Choices of one proposal.
struct TerrainRouteProposalParameters final
{
    /// Class of every new edge, an index into the classes of the scene.
    uint32 Class = 0;
    /// First ID for new nodes and edges, above every ID in use; IDs then count up.
    uint32 FirstId = 1;
    /// Positive number of states each path search may settle.
    uint32 MaximumSearchStates = DEFAULT_TERRAIN_ROUTE_SEARCH_STATES;
};

/// @brief An owned network.
struct TerrainRouteNetwork final
{
    /// Nodes in ascending order of ID.
    foundation::Array<TerrainRouteNode> Nodes;
    /// Edges in ascending order of ID.
    foundation::Array<TerrainRouteEdge> Edges;
    /// Waypoints of the edges.
    foundation::Array<foundation::math::Vector2> WaypointsMetres;
    /// First ID that is still free.
    uint32 NextId = 1;
};

/// @brief Propose junctions and edges that connect every anchor.
///
/// Anchors, locked junctions, locked edges, edges with waypoints and the nodes at their ends stay exactly as they are.
/// Other junctions and edges are replaced. Starting at the node with the lowest ID, the proposal repeatedly adds the
/// cheapest path from the connected network to a node outside it. A path may leave a new edge between its ends, which
/// places a junction there. A replaced junction or edge that reappears at the same sample or between the same nodes
/// keeps its ID.
///
/// This grows one tree greedily, the heuristic known from Takahashi and Matsuyama's work on Steiner trees. It does not
/// search all networks and adds no loops. A node that no path reaches gets an edge to the nearest connected node, so
/// TryRouteTerrainNetwork can name the rule in the way.
/// @param scene Ground, water, classes and protected areas.
/// @param network The current network, in any order.
/// @param parameters Class, IDs and search limit.
/// @param outNetwork Replaced only on Success; independent of the order of the nodes and edges.
[[nodiscard]] TerrainRouteStatus TryProposeTerrainRouteNetwork(const TerrainRouteScene& scene,
                                                               const TerrainRouteNetworkView& network,
                                                               const TerrainRouteProposalParameters& parameters,
                                                               TerrainRouteNetwork& outNetwork) noexcept;
} // namespace ludus::content::terrain
