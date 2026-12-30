#include "internal/world_terrain_routes.h"

#include "internal/world_settlements.h"
#include "internal/world_terrain.h"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QJsonValue>
#include <QStringList>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace terrain = content::terrain;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::Move;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

constexpr QLatin1StringView PLACES_FIELD("places");
constexpr QLatin1StringView LINKS_FIELD("links");
constexpr QLatin1StringView AREAS_FIELD("protectedAreas");
constexpr QLatin1StringView CLASSES_FIELD("classes");
constexpr QLatin1StringView NEXT_ID_FIELD("nextId");
constexpr QLatin1StringView ID_FIELD("id");
constexpr QLatin1StringView KIND_FIELD("kind");
constexpr QLatin1StringView NAME_FIELD("name");
constexpr QLatin1StringView LOCKED_FIELD("locked");
constexpr QLatin1StringView POSITION_FIELD("position");
constexpr QLatin1StringView FROM_FIELD("from");
constexpr QLatin1StringView TO_FIELD("to");
constexpr QLatin1StringView CLASS_FIELD("class");
constexpr QLatin1StringView WAYPOINTS_FIELD("waypoints");
constexpr QLatin1StringView RADIUS_FIELD("radius");
constexpr QLatin1StringView CROSSING_FIELD("crossing");
constexpr QLatin1StringView ANCHOR_KIND("anchor");
constexpr QLatin1StringView JUNCTION_KIND("junction");
constexpr qsizetype ROUTE_FIELDS = 5;
constexpr qsizetype PLACE_FIELDS = 5;
constexpr qsizetype LINK_FIELDS = 6;
constexpr qsizetype AREA_FIELDS = 2;
/// Largest ID a recipe may hold; JSON numbers stay exact far beyond it.
constexpr uint32 MAX_ROUTE_ID = 1U << 30U;
constexpr float64 PERCENT = 100;
/// Steps per unit of the values that alternatives show and store: a tenth of a percent, and a tenth of a metre.
constexpr float64 GRADE_STEPS = 1000;
constexpr float64 METRE_STEPS = 10;
/// Shortest dash, and shortest gap after it, in metres.
constexpr float32 MINIMUM_DASH_METRES = 1.5F;
/// Dashes and gaps along a whole refused route, so they stay apart whenever the route fits the view.
constexpr float32 DASHES_AND_GAPS = 20;
/// Distance between the surface points of a straight line, in metres.
constexpr float32 LINE_STEP_METRES = 3;
constexpr float32 PLACE_MARKER_METRES = 1.5F;
constexpr int32 AREA_SEGMENTS = 32;

constexpr foundation::StaticArray<QLatin1StringView, TERRAIN_ROUTE_CLASS_COUNT> CLASS_NAMES{QLatin1StringView("road"),
                                                                                            QLatin1StringView("trail")};
constexpr foundation::StaticArray<QLatin1StringView, 3> CROSSING_NAMES{// ludus-style: magic-number policy count
                                                                       QLatin1StringView("none"),
                                                                       QLatin1StringView("ford"),
                                                                       QLatin1StringView("bridge")};

/// A number of a route class and its recipe field.
struct ClassField final
{
    QLatin1StringView Name;
    float32 terrain::TerrainRouteClass::* Member;
};
constexpr usize CLASS_NUMBER_COUNT = 11;
constexpr foundation::StaticArray<ClassField, CLASS_NUMBER_COUNT> CLASS_FIELDS{
    ClassField{QLatin1StringView("width"), &terrain::TerrainRouteClass::WidthMetres},
    ClassField{QLatin1StringView("maximumGrade"), &terrain::TerrainRouteClass::MaximumGrade},
    ClassField{QLatin1StringView("bendRadius"), &terrain::TerrainRouteClass::MinimumBendRadiusMetres},
    ClassField{QLatin1StringView("maximumEarthwork"), &terrain::TerrainRouteClass::MaximumEarthworkMetres},
    ClassField{QLatin1StringView("maximumSpan"), &terrain::TerrainRouteClass::MaximumSpanMetres},
    ClassField{QLatin1StringView("maximumFordDepth"), &terrain::TerrainRouteClass::MaximumFordDepthMetres},
    ClassField{QLatin1StringView("climbCost"), &terrain::TerrainRouteClass::ClimbCost},
    ClassField{QLatin1StringView("earthworkCost"), &terrain::TerrainRouteClass::EarthworkCost},
    ClassField{QLatin1StringView("crossingCost"), &terrain::TerrainRouteClass::CrossingCost},
    ClassField{QLatin1StringView("crossingCostPerMetre"), &terrain::TerrainRouteClass::CrossingCostPerMetre},
    ClassField{QLatin1StringView("switchbackCost"), &terrain::TerrainRouteClass::SwitchbackCost}};

[[nodiscard]] math::Vector2 GetHalfExtent(const QJsonObject& recipe)
{
    return {static_cast<float32>(recipe.value(QStringLiteral("width")).toDouble() * 0.5),
            static_cast<float32>(recipe.value(QStringLiteral("depth")).toDouble() * 0.5)};
}

[[nodiscard]] bool ReadPosition(const QJsonValue& value, math::Vector2 halfExtentMesh, math::Vector2& outPositionMesh)
{
    const QJsonArray pair = value.toArray();
    if (pair.size() != 2 || pair[0].isDouble() == false || pair[1].isDouble() == false)
    {
        return false;
    }
    const math::Vector2 positionMesh{static_cast<float32>(pair[0].toDouble()),
                                     static_cast<float32>(pair[1].toDouble())};
    if ((math::Abs(positionMesh.X) <= halfExtentMesh.X && math::Abs(positionMesh.Y) <= halfExtentMesh.Y) == false)
    {
        return false;
    }
    outPositionMesh = positionMesh;
    return true;
}

[[nodiscard]] QJsonArray WritePosition(math::Vector2 positionMesh)
{
    return {static_cast<float64>(positionMesh.X), static_cast<float64>(positionMesh.Y)};
}

[[nodiscard]] bool ReadId(const QJsonValue& value, uint32& outId)
{
    const float64 number = value.toDouble();
    if ((number >= 1 && number <= MAX_ROUTE_ID) == false || number != math::Floor(number))
    {
        return false;
    }
    outId = static_cast<uint32>(number);
    return true;
}

template <usize COUNT>
[[nodiscard]] bool
ReadName(const QJsonValue& value, const foundation::StaticArray<QLatin1StringView, COUNT>& names, usize& outIndex)
{
    for (usize index = 0; index < COUNT; ++index)
    {
        if (value.toString() == names[index])
        {
            outIndex = index;
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool ReadPlace(const QJsonValue& value, math::Vector2 halfExtentMesh, TerrainRoutePlace& outPlace)
{
    const QJsonObject place = value.toObject();
    const QString kind = place.value(KIND_FIELD).toString();
    outPlace.Name = place.value(NAME_FIELD).toString();
    outPlace.NodeMesh.Kind =
        kind == ANCHOR_KIND ? terrain::TerrainRouteNodeKind::Anchor : terrain::TerrainRouteNodeKind::Junction;
    outPlace.NodeMesh.IsLocked = place.value(LOCKED_FIELD).toBool();
    if (place.size() != PLACE_FIELDS && (place.size() != PLACE_FIELDS + 1 || kind != ANCHOR_KIND ||
                                         ReadSettlement(place, outPlace.Settlement) == false))
    {
        return false;
    }
    return (kind == ANCHOR_KIND || kind == JUNCTION_KIND) && place.value(NAME_FIELD).isString() == true &&
           outPlace.Name.size() <= MAX_TERRAIN_ROUTE_NAME_LENGTH && place.value(LOCKED_FIELD).isBool() == true &&
           ReadId(place.value(ID_FIELD), outPlace.NodeMesh.Id) == true &&
           ReadPosition(place.value(POSITION_FIELD), halfExtentMesh, outPlace.NodeMesh.PositionMetres) == true;
}

[[nodiscard]] bool ReadRoute(const QJsonValue& value, math::Vector2 halfExtentMesh, TerrainPlannedRoute& outRoute)
{
    const QJsonObject route = value.toObject();
    usize routeClass = 0;
    if (route.size() != LINK_FIELDS || ReadId(route.value(ID_FIELD), outRoute.Id) == false ||
        ReadId(route.value(FROM_FIELD), outRoute.FromPlace) == false ||
        ReadId(route.value(TO_FIELD), outRoute.ToPlace) == false || outRoute.FromPlace == outRoute.ToPlace ||
        ReadName(route.value(CLASS_FIELD), CLASS_NAMES, routeClass) == false ||
        route.value(LOCKED_FIELD).isBool() == false || route.value(WAYPOINTS_FIELD).isArray() == false)
    {
        return false;
    }
    outRoute.Class = static_cast<TerrainRouteClassKind>(routeClass);
    outRoute.IsLocked = route.value(LOCKED_FIELD).toBool();
    for (const QJsonValue waypoint : route.value(WAYPOINTS_FIELD).toArray())
    {
        math::Vector2 positionMesh;
        if (ReadPosition(waypoint, halfExtentMesh, positionMesh) == false)
        {
            return false;
        }
        outRoute.WaypointsMesh.append(positionMesh);
    }
    return true;
}

[[nodiscard]] bool ReadClass(const QJsonValue& value, terrain::TerrainRouteClass& outClass)
{
    const QJsonObject saved = value.toObject();
    usize crossing = 0;
    if (saved.size() != static_cast<qsizetype>(CLASS_NUMBER_COUNT) + 1 ||
        ReadName(saved.value(CROSSING_FIELD), CROSSING_NAMES, crossing) == false)
    {
        return false;
    }
    outClass.Crossing = static_cast<terrain::TerrainCrossingPolicy>(crossing);
    for (const ClassField& field : CLASS_FIELDS)
    {
        if (saved.value(field.Name).isDouble() == false)
        {
            return false;
        }
        outClass.*field.Member = static_cast<float32>(saved.value(field.Name).toDouble());
    }
    return terrain::IsTerrainRouteClassValid(outClass);
}

[[nodiscard]] QJsonObject WriteClass(const terrain::TerrainRouteClass& routeClass)
{
    QJsonObject saved{{CROSSING_FIELD, QString(CROSSING_NAMES[static_cast<usize>(routeClass.Crossing)])}};
    for (const ClassField& field : CLASS_FIELDS)
    {
        saved.insert(field.Name, static_cast<float64>(routeClass.*field.Member));
    }
    return saved;
}

[[nodiscard]] bool HasPlace(const TerrainRouteSettings& settings, uint32 id)
{
    for (const TerrainRoutePlace& place : settings.Places)
    {
        if (place.NodeMesh.Id == id)
        {
            return true;
        }
    }
    return false;
}

/// Whether IDs are unique and below NextId and every route joins two places of the network.
[[nodiscard]] bool AreIdsConsistent(const TerrainRouteSettings& settings)
{
    QList<uint32> ids;
    for (const TerrainRoutePlace& place : settings.Places)
    {
        ids.append(place.NodeMesh.Id);
    }
    for (const TerrainPlannedRoute& route : settings.Routes)
    {
        if (HasPlace(settings, route.FromPlace) == false || HasPlace(settings, route.ToPlace) == false)
        {
            return false;
        }
        ids.append(route.Id);
    }
    for (qsizetype index = 0; index < ids.size(); ++index)
    {
        if (ids[index] >= settings.NextId || ids.indexOf(ids[index], index + 1) != -1)
        {
            return false;
        }
    }
    return true;
}

/// A network on the kernel's grid: the ground, the water and the authored entries in metres from the first sample.
struct RouteProblem final
{
    TerrainRouteSettings Settings;
    TerrainBuild Ground;
    QList<float32> ElevationMetres;
    QList<float32> WaterSurfaceMetres;
    QList<terrain::TerrainProtectedArea> Areas;
    QList<terrain::TerrainRouteNode> Nodes;
    QList<terrain::TerrainRouteEdge> Edges;
    QList<math::Vector2> WaypointsMetres;
    math::Vector2 OriginMesh;
};

template <typename ElementType>
[[nodiscard]] foundation::BorrowedView<const ElementType> View(const QList<ElementType>& values)
{
    return {values.constData(), static_cast<usize>(values.size())};
}

[[nodiscard]] terrain::TerrainRouteScene MakeScene(const RouteProblem& problem)
{
    return
    {
        .Grid = problem.Ground.Grid,
        .ElevationMetres = View(problem.ElevationMetres),
        .WaterSurfaceMetres = View(problem.WaterSurfaceMetres),
        .Classes = {problem.Settings.Classes.GetData(), TERRAIN_ROUTE_CLASS_COUNT},
        .ProtectedAreas = View(problem.Areas),
    };
}

[[nodiscard]] terrain::TerrainRouteNetworkView MakeNetwork(const RouteProblem& problem)
{
    return
    {
        .Nodes = View(problem.Nodes),
        .Edges = View(problem.Edges),
        .WaypointsMetres = View(problem.WaypointsMetres),
    };
}

[[nodiscard]] bool MakeProblem(const QJsonObject& recipe, RouteProblem& outProblem, QString& outError)
{
    if (ReadTerrainRoutes(recipe, outProblem.Settings, outError) == false ||
        BuildTerrainGround(recipe, outProblem.Ground, outError) == false)
    {
        return false;
    }
    const QList<math::Vector3>& positionsMesh = outProblem.Ground.Mesh.Positions;
    const TerrainWaterLevels& water = outProblem.Ground.WaterLevels;
    outProblem.OriginMesh = {positionsMesh.first().X, positionsMesh.first().Z};
    outProblem.ElevationMetres.reserve(positionsMesh.size());
    for (const math::Vector3& positionMesh : positionsMesh)
    {
        outProblem.ElevationMetres.append(positionMesh.Y);
    }
    if (water.IsWet.size() == positionsMesh.size())
    {
        outProblem.WaterSurfaceMetres = outProblem.ElevationMetres;
        for (qsizetype sample = 0; sample < positionsMesh.size(); ++sample)
        {
            if (water.IsWet[sample] != 0)
            {
                outProblem.WaterSurfaceMetres[sample] = math::Max(water.LevelMesh[sample], positionsMesh[sample].Y);
            }
        }
    }
    outProblem.Areas = outProblem.Settings.AreasMesh;
    for (terrain::TerrainProtectedArea& area : outProblem.Areas)
    {
        area.CentreMetres = area.CentreMetres - outProblem.OriginMesh;
    }
    for (const TerrainRoutePlace& place : outProblem.Settings.Places)
    {
        terrain::TerrainRouteNode node = place.NodeMesh;
        node.PositionMetres = node.PositionMetres - outProblem.OriginMesh;
        outProblem.Nodes.append(node);
    }
    for (const TerrainPlannedRoute& route : outProblem.Settings.Routes)
    {
        outProblem.Edges.append(
        {
            .Id = route.Id,
            .FromNode = route.FromPlace,
            .ToNode = route.ToPlace,
            .Class = static_cast<uint32>(route.Class),
            .IsLocked = route.IsLocked,
            .FirstWaypoint = static_cast<uint32>(outProblem.WaypointsMetres.size()),
            .WaypointCount = static_cast<uint32>(route.WaypointsMesh.size()),
        });
        for (const math::Vector2 waypointMesh : route.WaypointsMesh)
        {
            outProblem.WaypointsMetres.append(waypointMesh - outProblem.OriginMesh);
        }
    }
    return true;
}

[[nodiscard]] QString DescribeStatus(terrain::TerrainRouteStatus status)
{
    switch (status)
    {
        case terrain::TerrainRouteStatus::CapacityExceeded:
            return QStringLiteral("The network needs more than %1 places, %2 routes or %3 waypoints. Remove some, or "
                                  "plan part of the network on another terrain.")
                .arg(terrain::MAX_TERRAIN_ROUTE_NODES)
                .arg(terrain::MAX_TERRAIN_ROUTE_EDGES)
                .arg(terrain::MAX_TERRAIN_ROUTE_WAYPOINTS);
        case terrain::TerrainRouteStatus::AllocationFailed:
            return QStringLiteral("Not enough memory to plan the routes. Close other windows, then change the network "
                                  "to try again.");
        case terrain::TerrainRouteStatus::Success:
        case terrain::TerrainRouteStatus::InvalidGrid:
        case terrain::TerrainRouteStatus::InvalidStorage:
        case terrain::TerrainRouteStatus::InvalidArgument:
        case terrain::TerrainRouteStatus::NonFiniteInput:
            break;
    }
    return QStringLiteral("The routes could not be planned on this terrain. Keep every place inside the terrain and "
                          "reset the class rules.");
}

[[nodiscard]] QString FormatMetres(float32 metres)
{
    return QString::number(static_cast<float64>(metres), 'f', 1);
}

[[nodiscard]] QString FormatPercent(float32 grade)
{
    return QString::number(static_cast<float64>(grade) * PERCENT, 'f', 1);
}

/// The broken rule as a clause without a capital or a full stop.
[[nodiscard]] QString DescribeFinding(const terrain::TerrainRouteFinding& finding)
{
    const QString value = FormatMetres(finding.Value);
    const QString limit = FormatMetres(finding.Limit);
    switch (finding.Rule)
    {
        case terrain::TerrainRouteRule::None:
            break;
        case terrain::TerrainRouteRule::Grade:
            return QStringLiteral("it climbs at %1 %, and the limit is %2 %")
                .arg(FormatPercent(finding.Value), FormatPercent(finding.Limit));
        case terrain::TerrainRouteRule::BendRadius:
            return QStringLiteral("it bends with a radius of %1 m, and the smallest allowed is %2 m").arg(value, limit);
        case terrain::TerrainRouteRule::Earthwork:
            return QStringLiteral("it cuts or fills %1 m, and the limit is %2 m").arg(value, limit);
        case terrain::TerrainRouteRule::Water:
            return QStringLiteral("it meets water that this class may not cross");
        case terrain::TerrainRouteRule::Span:
            return QStringLiteral("its crossing spans %1 m, and the limit is %2 m").arg(value, limit);
        case terrain::TerrainRouteRule::FordDepth:
            return QStringLiteral("its ford is %1 m deep, and the limit is %2 m").arg(value, limit);
        case terrain::TerrainRouteRule::Clearance:
            return QStringLiteral("ground or water stands %1 m above its bridge deck").arg(value);
        case terrain::TerrainRouteRule::ProtectedArea:
            return QStringLiteral("it enters protected area %1").arg(finding.Area + 1);
        case terrain::TerrainRouteRule::SameEnds:
            return QStringLiteral("both ends are at the same terrain sample");
    }
    return QStringLiteral("it breaks a rule of its class");
}

/// Next step for an end that no route can leave.
[[nodiscard]] QString DescribeBlockedEnd(const terrain::TerrainRouteFinding& finding)
{
    switch (finding.Rule)
    {
        case terrain::TerrainRouteRule::Water:
            return QStringLiteral("An end lies in water %1 m deep. Move that place to dry ground.")
                .arg(FormatMetres(finding.Value));
        case terrain::TerrainRouteRule::ProtectedArea:
            return QStringLiteral("An end lies in protected area %1 or too close to it. Move the place or reduce the "
                                  "area.")
                .arg(finding.Area + 1);
        default:
            return QStringLiteral("Both ends are at the same terrain sample. Move one of the places.");
    }
}

/// Settings and wording of the change an alternative names. The stored limit is the shown one, rounded towards more
/// room, so it still admits the route.
[[nodiscard]] TerrainRouteRepair
MakeRepair(const RouteProblem& problem, const TerrainPlannedRoute& route, const terrain::TerrainRouteFinding& change)
{
    TerrainRouteRepair repair;
    repair.Settings = problem.Settings;
    terrain::TerrainRouteClass& routeClass = repair.Settings.Classes[static_cast<usize>(route.Class)];
    const QString classes =
        route.Class == TerrainRouteClassKind::Road ? QStringLiteral("roads") : QStringLiteral("trails");
    const float32 raised =
        static_cast<float32>(math::Ceil(static_cast<float64>(change.Value) * METRE_STEPS) / METRE_STEPS);
    const QString limitChange = QStringLiteral("This changes the rule for every one of the %1, from %2 m to %3 m.");
    switch (change.Rule)
    {
        case terrain::TerrainRouteRule::Grade:
            routeClass.MaximumGrade =
                static_cast<float32>(math::Ceil(static_cast<float64>(change.Value) * GRADE_STEPS) / GRADE_STEPS);
            repair.Action =
                QStringLiteral("Allow %1 % grades on %2").arg(FormatPercent(routeClass.MaximumGrade), classes);
            repair.Consequence = QStringLiteral("This changes the rule for every one of the %1, from %2 % to %3 %.")
                                     .arg(classes, FormatPercent(change.Limit), FormatPercent(routeClass.MaximumGrade));
            break;
        case terrain::TerrainRouteRule::BendRadius:
            routeClass.MinimumBendRadiusMetres =
                static_cast<float32>(math::Floor(static_cast<float64>(change.Value) * METRE_STEPS) / METRE_STEPS);
            repair.Action = QStringLiteral("Allow bends of %1 m radius on %2")
                                .arg(FormatMetres(routeClass.MinimumBendRadiusMetres), classes);
            repair.Consequence =
                limitChange.arg(classes, FormatMetres(change.Limit), FormatMetres(routeClass.MinimumBendRadiusMetres));
            break;
        case terrain::TerrainRouteRule::Earthwork:
            routeClass.MaximumEarthworkMetres = raised;
            repair.Action = QStringLiteral("Allow cuts and fills of %1 m on %2").arg(FormatMetres(raised), classes);
            repair.Consequence = limitChange.arg(classes, FormatMetres(change.Limit), FormatMetres(raised));
            break;
        case terrain::TerrainRouteRule::Span:
            routeClass.MaximumSpanMetres = raised;
            repair.Action = QStringLiteral("Allow crossings of %1 m on %2").arg(FormatMetres(raised), classes);
            repair.Consequence = limitChange.arg(classes, FormatMetres(change.Limit), FormatMetres(raised));
            break;
        case terrain::TerrainRouteRule::FordDepth:
            routeClass.MaximumFordDepthMetres = raised;
            repair.Action = QStringLiteral("Allow fords %1 m deep on %2").arg(FormatMetres(raised), classes);
            repair.Consequence = limitChange.arg(classes, FormatMetres(change.Limit), FormatMetres(raised));
            break;
        case terrain::TerrainRouteRule::Water:
            routeClass.Crossing = terrain::TerrainCrossingPolicy::Bridge;
            routeClass.MaximumSpanMetres = math::Max(routeClass.MaximumSpanMetres, raised);
            repair.Action = QStringLiteral("Bridge water on %1").arg(classes);
            repair.Consequence = QStringLiteral("Every one of the %1 may then bridge water up to %2 m wide. Each "
                                                "bridge stays an unverified proposal until it is built and tested.")
                                     .arg(classes, FormatMetres(routeClass.MaximumSpanMetres));
            break;
        case terrain::TerrainRouteRule::ProtectedArea:
            if (static_cast<qsizetype>(change.Area) < repair.Settings.AreasMesh.size())
            {
                repair.Settings.AreasMesh.removeAt(static_cast<qsizetype>(change.Area));
                repair.Action = QStringLiteral("Remove protected area %1").arg(change.Area + 1);
                repair.Consequence = QStringLiteral("This removes the area, so any route may enter it.");
            }
            break;
        case terrain::TerrainRouteRule::None:
        case terrain::TerrainRouteRule::Clearance:
        case terrain::TerrainRouteRule::SameEnds:
            break;
    }
    return repair;
}

[[nodiscard]] QString DescribeCrossings(const terrain::TerrainRoutes& routes, const terrain::TerrainRoute& route)
{
    QStringList crossings;
    for (uint32 index = route.FirstCrossing; index < route.FirstCrossing + route.CrossingCount; ++index)
    {
        const terrain::TerrainRouteCrossing& crossing = routes.Crossings[index];
        crossings.append(QStringLiteral("%1, %2 m long over water up to %3 m deep")
                             .arg(crossing.Kind == terrain::TerrainCrossingPolicy::Bridge ? QStringLiteral("bridge")
                                                                                          : QStringLiteral("ford"),
                                  FormatMetres(crossing.SpanMetres),
                                  FormatMetres(crossing.MaximumDepthMetres)));
    }
    return QStringLiteral("Proposed crossings: %1. They are unverified until something is built there and tested.")
        .arg(crossings.join(QStringLiteral("; ")));
}

void AppendRouteText(const RouteProblem& problem,
                     const TerrainPlannedRoute& planned,
                     const terrain::TerrainRoutes& routes,
                     const terrain::TerrainRoute& route,
                     TerrainRouteReport& outReport)
{
    QStringList lines;
    const bool isRouted = route.Status == terrain::TerrainRouteEdgeStatus::Routed;
    if (route.PointCount != 0)
    {
        lines.append(QStringLiteral("%1 m long, %2 m in a straight line. Climbs %3 m, descends %4 m, steepest %5 %. "
                                    "Cut %6 m³, fill %7 m³, switchbacks: %8. Cost %9 m, of which crossings are %10 m.")
                         .arg(FormatMetres(route.LengthMetres),
                              FormatMetres(route.StraightMetres),
                              FormatMetres(route.ClimbMetres),
                              FormatMetres(route.DescentMetres),
                              FormatPercent(route.MaximumGrade),
                              FormatMetres(route.CutCubicMetres),
                              FormatMetres(route.FillCubicMetres))
                         .arg(route.SwitchbackCount)
                         .arg(FormatMetres(route.CostMetres), FormatMetres(route.CrossingCostMetres)));
    }
    switch (route.Status)
    {
        case terrain::TerrainRouteEdgeStatus::Routed:
            outReport.State = QStringLiteral("%1 m").arg(FormatMetres(route.LengthMetres));
            break;
        case terrain::TerrainRouteEdgeStatus::Rejected: {
            outReport.State = QStringLiteral("breaks a rule");
            QStringList violations;
            for (uint32 index = route.FirstViolation; index < route.FirstViolation + route.ViolationCount; ++index)
            {
                violations.append(DescribeFinding(routes.Violations[index]));
            }
            lines.prepend(QStringLiteral("The curve through the waypoints is refused: %1. Move a waypoint or remove "
                                         "it.")
                              .arg(violations.join(QStringLiteral("; "))));
            break;
        }
        case terrain::TerrainRouteEdgeStatus::EndBlocked:
            outReport.State = QStringLiteral("end blocked");
            if (route.ViolationCount != 0)
            {
                lines.prepend(DescribeBlockedEnd(routes.Violations[route.FirstViolation]));
            }
            break;
        case terrain::TerrainRouteEdgeStatus::NoRoute:
            outReport.State = QStringLiteral("no route");
            lines.prepend(
                QStringLiteral("No route between the terrain's samples keeps the rules. The search tries straight "
                               "legs in 48 directions, so a curve through waypoints may still fit."));
            break;
        case terrain::TerrainRouteEdgeStatus::SearchLimit:
            outReport.State = QStringLiteral("search stopped");
            lines.prepend(QStringLiteral("The search stopped at its limit of %1 states, so a route may exist. Split "
                                         "the route with a junction or guide it with waypoints.")
                              .arg(terrain::DEFAULT_TERRAIN_ROUTE_SEARCH_STATES));
            break;
    }
    if (route.CrossingCount != 0)
    {
        lines.append(DescribeCrossings(routes, route));
    }
    if (route.Direct.Rule != terrain::TerrainRouteRule::None)
    {
        lines.append((isRouted == true ? QStringLiteral("It avoids the straight line because %1.")
                                       : QStringLiteral("The straight line fails first because %1."))
                         .arg(DescribeFinding(route.Direct)));
    }
    // The change that leaves the shortest route comes first.
    QStringList alternatives;
    QList<float32> lengthsMetres;
    for (uint32 index = route.FirstAlternative; index < route.FirstAlternative + route.AlternativeCount; ++index)
    {
        const terrain::TerrainRouteFinding& change = routes.Alternatives[index];
        TerrainRouteRepair repair = MakeRepair(problem, planned, change);
        if (repair.Action.isEmpty() == false)
        {
            qsizetype position = 0;
            while (position < lengthsMetres.size() && lengthsMetres[position] <= change.LengthMetres)
            {
                ++position;
            }
            lengthsMetres.insert(position, change.LengthMetres);
            alternatives.insert(position,
                                QStringLiteral("%1 (%2 m)").arg(repair.Action, FormatMetres(change.LengthMetres)));
            outReport.Repairs.insert(position, Move(repair));
        }
    }
    if (alternatives.isEmpty() == false)
    {
        lines.append(
            QStringLiteral("One of these changes admits a route: %1.").arg(alternatives.join(QStringLiteral("; "))));
    }
    else if (route.Status == terrain::TerrainRouteEdgeStatus::NoRoute)
    {
        lines.append(QStringLiteral("No single rule change admits a route. Move a place, add a junction or change the "
                                    "terrain."));
    }
    outReport.Text = lines.join(QLatin1Char('\n'));
}

/// Turns kernel positions into overlay lines on the ground.
class RouteLines final
{
public:
    explicit RouteLines(const RouteProblem& problem) : mProblem(problem) {}

    [[nodiscard]] math::Vector3 ToMesh(math::Vector3 pointMetres) const
    {
        return {pointMetres.X + mProblem.OriginMesh.X, pointMetres.Y, pointMetres.Z + mProblem.OriginMesh.Y};
    }

    /// Point on the ground, or on the water where it stands above.
    [[nodiscard]] math::Vector3 FindSurface(math::Vector2 positionMetres) const
    {
        const qsizetype sample =
            static_cast<qsizetype>(terrain::FindNearestTerrainSample(mProblem.Ground.Grid, positionMetres));
        const float32 ground = mProblem.ElevationMetres[sample];
        const float32 height = mProblem.WaterSurfaceMetres.isEmpty() == true
                                   ? ground
                                   : math::Max(ground, mProblem.WaterSurfaceMetres[sample]);
        return ToMesh({positionMetres.X, height, positionMetres.Y});
    }

    /// Point at the sample a place uses.
    [[nodiscard]] math::Vector3 FindSample(math::Vector2 positionMetres) const
    {
        return mProblem.Ground.Mesh
            .Positions[static_cast<qsizetype>(terrain::FindNearestTerrainSample(mProblem.Ground.Grid, positionMetres))];
    }

    static void AppendDiamond(math::Vector3 centreMesh, float32 radiusMetres, QList<QList<math::Vector3>>& outLinesMesh)
    {
        outLinesMesh.append({{centreMesh.X - radiusMetres, centreMesh.Y, centreMesh.Z},
                             {centreMesh.X, centreMesh.Y, centreMesh.Z - radiusMetres},
                             {centreMesh.X + radiusMetres, centreMesh.Y, centreMesh.Z},
                             {centreMesh.X, centreMesh.Y, centreMesh.Z + radiusMetres},
                             {centreMesh.X - radiusMetres, centreMesh.Y, centreMesh.Z}});
    }

    /// Both sides of a line, offset horizontally at each of its segments.
    static void AppendSides(const QList<math::Vector3>& lineMesh,
                            float32 halfWidthMetres,
                            QList<QList<math::Vector3>>& outLinesMesh)
    {
        for (const float32 side : {-halfWidthMetres, halfWidthMetres})
        {
            QList<math::Vector3> sideMesh;
            for (qsizetype point = 1; point < lineMesh.size(); ++point)
            {
                const math::Vector3 stepMesh = lineMesh[point] - lineMesh[point - 1];
                const float32 length = math::Sqrt((stepMesh.X * stepMesh.X) + (stepMesh.Z * stepMesh.Z));
                if (length > 0)
                {
                    const math::Vector3 offsetMesh{-stepMesh.Z * side / length, 0, stepMesh.X * side / length};
                    sideMesh.append(lineMesh[point - 1] + offsetMesh);
                    sideMesh.append(lineMesh[point] + offsetMesh);
                }
            }
            if (sideMesh.size() > 1)
            {
                outLinesMesh.append(Move(sideMesh));
            }
        }
    }

    /// Alternate dashes and gaps along a line. Each dash follows the line's own points.
    static void
    AppendDashes(const QList<math::Vector3>& lineMesh, float32 dashMetres, QList<QList<math::Vector3>>& outLinesMesh)
    {
        QList<math::Vector3> dashMesh = lineMesh.mid(0, 1);
        bool isDash = true;
        float32 remaining = dashMetres;
        for (qsizetype point = 1; point < lineMesh.size(); ++point)
        {
            const math::Vector3 startMesh = lineMesh[point - 1];
            const math::Vector3 stepMesh = lineMesh[point] - startMesh;
            const float32 length = math::Sqrt(math::Dot(stepMesh, stepMesh));
            float32 travelled = 0;
            while (travelled < length)
            {
                const float32 step = math::Min(remaining, length - travelled);
                travelled += step;
                remaining -= step;
                const math::Vector3 reachedMesh = startMesh + (stepMesh * (travelled / length));
                if (isDash == true)
                {
                    dashMesh.append(reachedMesh);
                }
                if (remaining > 0)
                {
                    continue;
                }
                if (isDash == true)
                {
                    outLinesMesh.append(dashMesh);
                }
                isDash = isDash == false;
                dashMesh = {reachedMesh};
                remaining = dashMetres;
            }
        }
        if (isDash == true && dashMesh.size() > 1)
        {
            outLinesMesh.append(dashMesh);
        }
    }

    /// The straight line between two places, over the surface.
    [[nodiscard]] QList<math::Vector3> MakeStraightLine(math::Vector2 fromMetres, math::Vector2 toMetres) const
    {
        const math::Vector2 stepMetres = toMetres - fromMetres;
        const float32 length = math::Sqrt(math::Dot(stepMetres, stepMetres));
        const int32 steps = math::Max(1, static_cast<int32>(length / LINE_STEP_METRES));
        QList<math::Vector3> lineMesh;
        for (int32 step = 0; step <= steps; ++step)
        {
            lineMesh.append(
                FindSurface(fromMetres + (stepMetres * (static_cast<float32>(step) / static_cast<float32>(steps)))));
        }
        return lineMesh;
    }

    [[nodiscard]] QList<math::Vector3> MakeCircle(math::Vector2 centreMetres, float32 radiusMetres) const
    {
        QList<math::Vector3> lineMesh;
        for (int32 segment = 0; segment <= AREA_SEGMENTS; ++segment)
        {
            const float32 angle = math::kTauF * static_cast<float32>(segment % AREA_SEGMENTS) / AREA_SEGMENTS;
            lineMesh.append(FindSurface(
                centreMetres + math::Vector2{radiusMetres * math::Cos(angle), radiusMetres * math::Sin(angle)}));
        }
        return lineMesh;
    }

private:
    const RouteProblem& mProblem;
};

[[nodiscard]] math::Vector2 FindNodePosition(const RouteProblem& problem, uint32 id)
{
    for (const terrain::TerrainRouteNode& node : problem.Nodes)
    {
        if (node.Id == id)
        {
            return node.PositionMetres;
        }
    }
    return {};
}

[[nodiscard]] float32 GetDashMetres(float32 routeMetres)
{
    return math::Max(MINIMUM_DASH_METRES, routeMetres / DASHES_AND_GAPS);
}

/// Solid where the route is accepted, two rails and end ties over a proposed crossing, dashes where it is refused.
void AppendRouteLines(const RouteProblem& problem,
                      const TerrainPlannedRoute& planned,
                      const terrain::TerrainRoutes& routes,
                      const terrain::TerrainRoute& route,
                      TerrainRouteReport& outReport)
{
    const RouteLines lines(problem);
    const float32 halfWidth = problem.Settings.Classes[static_cast<usize>(planned.Class)].WidthMetres * 0.5F;
    if (route.PointCount == 0)
    {
        const math::Vector2 fromMetres = FindNodePosition(problem, planned.FromPlace);
        const math::Vector2 toMetres = FindNodePosition(problem, planned.ToPlace);
        const math::Vector2 stepMetres = toMetres - fromMetres;
        RouteLines::AppendDashes(lines.MakeStraightLine(fromMetres, toMetres),
                                 GetDashMetres(math::Sqrt(math::Dot(stepMetres, stepMetres))),
                                 outReport.LinesMesh);
        return;
    }
    QList<math::Vector3> wholeMesh;
    QList<math::Vector3> lineMesh;
    const bool isRouted = route.Status == terrain::TerrainRouteEdgeStatus::Routed;
    const auto finishLine = [&]() -> void {
        if (lineMesh.size() > 1)
        {
            if (isRouted == true)
            {
                outReport.LinesMesh.append(lineMesh);
            }
            else
            {
                RouteLines::AppendDashes(lineMesh, GetDashMetres(route.LengthMetres), outReport.LinesMesh);
            }
        }
        lineMesh.clear();
    };
    for (uint32 point = route.FirstPoint; point < route.FirstPoint + route.PointCount; ++point)
    {
        const math::Vector3 pointMesh = lines.ToMesh(routes.PointsMetres[point]);
        wholeMesh.append(pointMesh);
        lineMesh.append(pointMesh);
        if ((routes.PointFlags[point] & terrain::TERRAIN_ROUTE_POINT_CROSSING) != 0 &&
            point + 1 < route.FirstPoint + route.PointCount)
        {
            finishLine();
            RouteLines::AppendSides({pointMesh, lines.ToMesh(routes.PointsMetres[point + 1])},
                                    halfWidth,
                                    outReport.LinesMesh);
            const qsizetype rail = outReport.LinesMesh.size();
            if (rail >= 2)
            {
                const QList<math::Vector3> leftMesh = outReport.LinesMesh[rail - 2];
                const QList<math::Vector3> rightMesh = outReport.LinesMesh[rail - 1];
                outReport.LinesMesh.append({leftMesh.first(), rightMesh.first()});
                outReport.LinesMesh.append({leftMesh.last(), rightMesh.last()});
            }
        }
    }
    finishLine();
    RouteLines::AppendSides(wholeMesh, halfWidth, outReport.SelectedLinesMesh);
}

[[nodiscard]] QString DescribeSummary(const RouteProblem& problem, const terrain::TerrainRoutes& routes)
{
    const terrain::TerrainRouteSummary& summary = routes.Summary;
    if (problem.Nodes.isEmpty() == true)
    {
        return QStringLiteral("Place at least two anchors, then propose a network or add routes yourself.");
    }
    if (problem.Edges.isEmpty() == true)
    {
        return QStringLiteral("There are no routes yet. Propose a network or add routes yourself.");
    }
    QStringList lines;
    lines.append(QStringLiteral("Places: %1. Routes: %2. Proposed crossings: %3.")
                     .arg(problem.Nodes.size())
                     .arg(problem.Edges.size())
                     .arg(routes.Crossings.GetSize()));
    if (summary.UnresolvedEdges != 0)
    {
        lines.append(QStringLiteral("Routes refused: %1. Select one to see why.").arg(summary.UnresolvedEdges));
    }
    lines.append(summary.ComponentsWithoutCrossings == 1 ? QStringLiteral("Every place connects without a crossing.")
                 : summary.Components == 1
                     ? QStringLiteral("Every place connects only if the crossings are built. Without them the network "
                                      "has %1 separate parts.")
                           .arg(summary.ComponentsWithoutCrossings)
                     : QStringLiteral("The network has %1 separate parts, and %2 without the crossings.")
                           .arg(summary.Components)
                           .arg(summary.ComponentsWithoutCrossings));
    lines.append(QStringLiteral("Searched %1 states, at most %2 per route search. The search covers the terrain's "
                                "samples, not every possible route.")
                     .arg(static_cast<qulonglong>(summary.SearchStates))
                     .arg(terrain::DEFAULT_TERRAIN_ROUTE_SEARCH_STATES));
    return lines.join(QLatin1Char('\n'));
}
} // namespace

bool ReadTerrainRoutes(const QJsonObject& recipe, TerrainRouteSettings& outSettings, QString& outError)
{
    TerrainRouteSettings settings;
    if (recipe.contains(TERRAIN_ROUTES_FIELD) == false)
    {
        outSettings = Move(settings);
        return true;
    }
    const QJsonObject saved = recipe.value(TERRAIN_ROUTES_FIELD).toObject();
    const math::Vector2 halfExtentMesh = GetHalfExtent(recipe);
    const QJsonArray places = saved.value(PLACES_FIELD).toArray();
    const QJsonArray links = saved.value(LINKS_FIELD).toArray();
    const QJsonArray areas = saved.value(AREAS_FIELD).toArray();
    const QJsonObject classes = saved.value(CLASSES_FIELD).toObject();
    if (saved.size() != ROUTE_FIELDS || saved.value(PLACES_FIELD).isArray() == false ||
        saved.value(LINKS_FIELD).isArray() == false || saved.value(AREAS_FIELD).isArray() == false ||
        classes.size() != static_cast<qsizetype>(TERRAIN_ROUTE_CLASS_COUNT) ||
        ReadId(saved.value(NEXT_ID_FIELD), settings.NextId) == false)
    {
        outError = QStringLiteral("The planned routes are incomplete. Open the World in a compatible editor, or turn "
                                  "off Plan routes to remove them.");
        return false;
    }
    if (static_cast<usize>(places.size()) > terrain::MAX_TERRAIN_ROUTE_NODES ||
        static_cast<usize>(links.size()) > terrain::MAX_TERRAIN_ROUTE_EDGES ||
        static_cast<usize>(areas.size()) > terrain::MAX_TERRAIN_PROTECTED_AREAS)
    {
        outError = QStringLiteral("Keep at most %1 places, %2 routes and %3 protected areas. Remove one to add "
                                  "another.")
                       .arg(terrain::MAX_TERRAIN_ROUTE_NODES)
                       .arg(terrain::MAX_TERRAIN_ROUTE_EDGES)
                       .arg(terrain::MAX_TERRAIN_PROTECTED_AREAS);
        return false;
    }
    for (usize index = 0; index < TERRAIN_ROUTE_CLASS_COUNT; ++index)
    {
        if (ReadClass(classes.value(CLASS_NAMES[index]), settings.Classes[index]) == false)
        {
            outError = QStringLiteral("Keep the %1 rules positive and the cost of a metre of crossing at 1 or more.")
                           .arg(CLASS_NAMES[index]);
            return false;
        }
    }
    for (const QJsonValue value : places)
    {
        TerrainRoutePlace place;
        if (ReadPlace(value, halfExtentMesh, place) == false)
        {
            outError = QStringLiteral("Keep place %1 inside the terrain and its name within %2 characters. Check its "
                                      "settlement settings or restore the saved anchor.")
                           .arg(settings.Places.size() + 1)
                           .arg(MAX_TERRAIN_ROUTE_NAME_LENGTH);
            return false;
        }
        settings.Places.append(Move(place));
    }
    qsizetype waypoints = 0;
    for (const QJsonValue value : links)
    {
        TerrainPlannedRoute route;
        if (ReadRoute(value, halfExtentMesh, route) == false)
        {
            outError = QStringLiteral("Connect route %1 to two different places and keep its waypoints inside the "
                                      "terrain.")
                           .arg(settings.Routes.size() + 1);
            return false;
        }
        waypoints += route.WaypointsMesh.size();
        settings.Routes.append(Move(route));
    }
    if (static_cast<usize>(waypoints) > terrain::MAX_TERRAIN_ROUTE_WAYPOINTS)
    {
        outError = QStringLiteral("Keep at most %1 waypoints over all routes. Remove one to add another.")
                       .arg(terrain::MAX_TERRAIN_ROUTE_WAYPOINTS);
        return false;
    }
    for (const QJsonValue value : areas)
    {
        const QJsonObject area = value.toObject();
        terrain::TerrainProtectedArea areaMesh;
        areaMesh.RadiusMetres = static_cast<float32>(area.value(RADIUS_FIELD).toDouble());
        if (area.size() != AREA_FIELDS ||
            ReadPosition(area.value(POSITION_FIELD), halfExtentMesh, areaMesh.CentreMetres) == false ||
            (areaMesh.RadiusMetres > 0 &&
             static_cast<float64>(areaMesh.RadiusMetres) <= MAX_TERRAIN_PROTECTED_RADIUS_METRES) == false)
        {
            outError = QStringLiteral("Keep protected area %1 centred inside the terrain and its radius above 0 to %2 "
                                      "m.")
                           .arg(settings.AreasMesh.size() + 1)
                           .arg(MAX_TERRAIN_PROTECTED_RADIUS_METRES);
            return false;
        }
        settings.AreasMesh.append(areaMesh);
    }
    if (AreIdsConsistent(settings) == false)
    {
        outError = QStringLiteral("The planned routes repeat an ID or name a missing place. Open the World in a "
                                  "compatible editor, or turn off Plan routes to remove them.");
        return false;
    }
    outSettings = Move(settings);
    return true;
}

void WriteTerrainRoutes(const TerrainRouteSettings& settings, QJsonObject& inoutRecipe)
{
    QJsonArray places;
    for (const TerrainRoutePlace& place : settings.Places)
    {
        const bool isAnchor = place.NodeMesh.Kind == terrain::TerrainRouteNodeKind::Anchor;
        QJsonObject savedPlace{{ID_FIELD, static_cast<float64>(place.NodeMesh.Id)},
                               {KIND_FIELD, QString(isAnchor == true ? ANCHOR_KIND : JUNCTION_KIND)},
                               {NAME_FIELD, place.Name},
                               {LOCKED_FIELD, place.NodeMesh.IsLocked},
                               {POSITION_FIELD, WritePosition(place.NodeMesh.PositionMetres)}};
        WriteSettlement(place.Settlement, savedPlace);
        places.append(savedPlace);
    }
    QJsonArray links;
    for (const TerrainPlannedRoute& route : settings.Routes)
    {
        QJsonArray waypoints;
        for (const math::Vector2 waypointMesh : route.WaypointsMesh)
        {
            waypoints.append(WritePosition(waypointMesh));
        }
        links.append(QJsonObject{{ID_FIELD, static_cast<float64>(route.Id)},
                                 {FROM_FIELD, static_cast<float64>(route.FromPlace)},
                                 {TO_FIELD, static_cast<float64>(route.ToPlace)},
                                 {CLASS_FIELD, QString(CLASS_NAMES[static_cast<usize>(route.Class)])},
                                 {LOCKED_FIELD, route.IsLocked},
                                 {WAYPOINTS_FIELD, waypoints}});
    }
    QJsonArray areas;
    for (const terrain::TerrainProtectedArea& area : settings.AreasMesh)
    {
        areas.append(QJsonObject{{POSITION_FIELD, WritePosition(area.CentreMetres)},
                                 {RADIUS_FIELD, static_cast<float64>(area.RadiusMetres)}});
    }
    QJsonObject classes;
    for (usize index = 0; index < TERRAIN_ROUTE_CLASS_COUNT; ++index)
    {
        classes.insert(CLASS_NAMES[index], WriteClass(settings.Classes[index]));
    }
    inoutRecipe.insert(TERRAIN_ROUTES_FIELD,
                       QJsonObject{{PLACES_FIELD, places},
                                   {LINKS_FIELD, links},
                                   {AREAS_FIELD, areas},
                                   {CLASSES_FIELD, classes},
                                   {NEXT_ID_FIELD, static_cast<float64>(settings.NextId)}});
    SetTerrainRecipeVersion(inoutRecipe);
}

qsizetype RemoveClippedTerrainRoutes(const QJsonObject& previous, QJsonObject& inoutRecipe)
{
    const math::Vector2 previousHalfExtentMesh = GetHalfExtent(previous);
    const math::Vector2 halfExtentMesh = GetHalfExtent(inoutRecipe);
    if (inoutRecipe.contains(TERRAIN_ROUTES_FIELD) == false ||
        (halfExtentMesh.X >= previousHalfExtentMesh.X && halfExtentMesh.Y >= previousHalfExtentMesh.Y))
    {
        return 0;
    }
    // Read against the footprint the entries were placed in; an entry outside that one stays, and reading reports it.
    QJsonObject original = inoutRecipe;
    original.insert(QStringLiteral("width"), previous.value(QStringLiteral("width")));
    original.insert(QStringLiteral("depth"), previous.value(QStringLiteral("depth")));
    TerrainRouteSettings settings;
    QString error;
    if (ReadTerrainRoutes(original, settings, error) == false)
    {
        return 0;
    }
    const auto isOutside = [halfExtentMesh](math::Vector2 positionMesh) -> bool {
        return math::Abs(positionMesh.X) > halfExtentMesh.X || math::Abs(positionMesh.Y) > halfExtentMesh.Y;
    };
    const qsizetype before = settings.Places.size() + settings.Routes.size() + settings.AreasMesh.size();
    settings.Routes.removeIf([&isOutside](const TerrainPlannedRoute& route) -> bool {
        for (const math::Vector2 waypointMesh : route.WaypointsMesh)
        {
            if (isOutside(waypointMesh) == true)
            {
                return true;
            }
        }
        return false;
    });
    const QList<TerrainRoutePlace> places = settings.Places;
    for (const TerrainRoutePlace& place : places)
    {
        if (isOutside(place.NodeMesh.PositionMetres) == true)
        {
            RemoveTerrainRoutePlace(place.NodeMesh.Id, settings);
        }
    }
    settings.AreasMesh.removeIf(
        [&isOutside](const terrain::TerrainProtectedArea& area) -> bool { return isOutside(area.CentreMetres); });
    const qsizetype removed = before - settings.Places.size() - settings.Routes.size() - settings.AreasMesh.size();
    if (removed != 0)
    {
        WriteTerrainRoutes(settings, inoutRecipe);
    }
    return removed;
}

QString DescribeRemovedSettlements(const QJsonObject& previous, const QJsonObject& candidate)
{
    if (previous.value(TERRAIN_ROUTES_FIELD) == candidate.value(TERRAIN_ROUTES_FIELD))
    {
        return {};
    }
    TerrainRouteSettings saved;
    TerrainRouteSettings next;
    QString error;
    if (ReadTerrainRoutes(previous, saved, error) == false || ReadTerrainRoutes(candidate, next, error) == false)
    {
        return {};
    }
    QStringList removed;
    for (const TerrainRoutePlace& place : saved.Places)
    {
        if (place.Settlement.IsEnabled == false)
        {
            continue;
        }
        bool isKept = false;
        for (const TerrainRoutePlace& other : next.Places)
        {
            if (other.NodeMesh.Id == place.NodeMesh.Id && other.Settlement.IsEnabled == true)
            {
                isKept = true;
                break;
            }
        }
        if (isKept == false)
        {
            removed.append(QStringLiteral("%1 (#%2)")
                               .arg(DescribeTerrainRoutePlace(saved, place.NodeMesh.Id))
                               .arg(place.NodeMesh.Id));
        }
    }
    return removed.join(QStringLiteral(", "));
}

void RemoveTerrainRoutePlace(uint32 id, TerrainRouteSettings& inoutSettings)
{
    inoutSettings.Routes.removeIf(
        [id](const TerrainPlannedRoute& route) -> bool { return route.FromPlace == id || route.ToPlace == id; });
    inoutSettings.Places.removeIf([id](const TerrainRoutePlace& place) -> bool { return place.NodeMesh.Id == id; });
}

QString DescribeTerrainRoutePlace(const TerrainRouteSettings& settings, uint32 id)
{
    for (const TerrainRoutePlace& place : settings.Places)
    {
        if (place.NodeMesh.Id == id)
        {
            return place.Name.isEmpty() == false ? place.Name
                   : place.NodeMesh.Kind == terrain::TerrainRouteNodeKind::Anchor
                       ? QStringLiteral("Anchor %1").arg(id)
                       : QStringLiteral("Junction %1").arg(id);
        }
    }
    return QStringLiteral("?");
}

bool SolveTerrainRoutes(const QJsonObject& recipe, TerrainRouteBuild& outBuild, QString& outError)
{
    RouteProblem problem;
    if (MakeProblem(recipe, problem, outError) == false)
    {
        return false;
    }
    terrain::TerrainRoutes routes;
    const terrain::TerrainRouteStatus status =
        terrain::TryRouteTerrainNetwork(MakeScene(problem),
                                        MakeNetwork(problem),
                                        terrain::DEFAULT_TERRAIN_ROUTE_SEARCH_STATES,
                                        routes);
    if (status != terrain::TerrainRouteStatus::Success)
    {
        outError = DescribeStatus(status);
        return false;
    }
    TerrainRouteBuild build;
    const RouteLines lines(problem);
    for (const terrain::TerrainRouteNode& node : problem.Nodes)
    {
        TerrainRouteReport report;
        report.Id = node.Id;
        const math::Vector3 centreMesh = lines.FindSample(node.PositionMetres);
        RouteLines::AppendDiamond(centreMesh, PLACE_MARKER_METRES, report.LinesMesh);
        RouteLines::AppendDiamond(centreMesh, 2 * PLACE_MARKER_METRES, report.SelectedLinesMesh);
        build.Reports.append(Move(report));
    }
    for (const TerrainPlannedRoute& planned : problem.Settings.Routes)
    {
        for (const terrain::TerrainRoute& route : routes.Routes)
        {
            if (route.Edge != planned.Id)
            {
                continue;
            }
            TerrainRouteReport report;
            report.Id = planned.Id;
            AppendRouteText(problem, planned, routes, route, report);
            AppendRouteLines(problem, planned, routes, route, report);
            for (const math::Vector2 waypointMesh : planned.WaypointsMesh)
            {
                RouteLines::AppendDiamond(lines.FindSurface(waypointMesh - problem.OriginMesh),
                                          PLACE_MARKER_METRES * 0.5F,
                                          report.LinesMesh);
            }
            build.Reports.append(Move(report));
        }
    }
    for (const terrain::TerrainProtectedArea& area : problem.Areas)
    {
        build.AreaLinesMesh.append(lines.MakeCircle(area.CentreMetres, area.RadiusMetres));
    }
    build.Summary = DescribeSummary(problem, routes);
    PlanSettlements(problem.Settings, problem.Ground, routes, build);
    outBuild = Move(build);
    return true;
}

bool ProposeTerrainRoutes(const QJsonObject& recipe,
                          TerrainRouteClassKind kind,
                          TerrainRouteSettings& outSettings,
                          QString& outError)
{
    RouteProblem problem;
    if (MakeProblem(recipe, problem, outError) == false)
    {
        return false;
    }
    if (problem.Nodes.size() < 2)
    {
        outError = QStringLiteral("Place at least two anchors, then propose a network.");
        return false;
    }
    terrain::TerrainRouteNetwork network;
    const terrain::TerrainRouteStatus status =
        terrain::TryProposeTerrainRouteNetwork(MakeScene(problem),
                                               MakeNetwork(problem),
                                               {
                                                   .Class = static_cast<uint32>(kind),
                                                   .FirstId = problem.Settings.NextId,
                                               },
                                               network);
    if (status != terrain::TerrainRouteStatus::Success)
    {
        outError = DescribeStatus(status);
        return false;
    }
    TerrainRouteSettings settings = problem.Settings;
    settings.NextId = network.NextId;
    settings.Places.clear();
    settings.Routes.clear();
    for (const terrain::TerrainRouteNode& node : network.Nodes)
    {
        TerrainRoutePlace place;
        place.NodeMesh = node;
        place.NodeMesh.PositionMetres = node.PositionMetres + problem.OriginMesh;
        for (const TerrainRoutePlace& previous : problem.Settings.Places)
        {
            if (previous.NodeMesh.Id == node.Id)
            {
                // Keep the authored coordinates and name exactly.
                place = previous;
            }
        }
        settings.Places.append(Move(place));
    }
    for (const terrain::TerrainRouteEdge& edge : network.Edges)
    {
        TerrainPlannedRoute route
        {
            .Id = edge.Id,
            .FromPlace = edge.FromNode,
            .ToPlace = edge.ToNode,
            .Class = static_cast<TerrainRouteClassKind>(edge.Class),
            .IsLocked = edge.IsLocked,
            .WaypointsMesh = {},
        };
        for (const TerrainPlannedRoute& previous : problem.Settings.Routes)
        {
            if (previous.Id == edge.Id && edge.WaypointCount != 0)
            {
                route.WaypointsMesh = previous.WaypointsMesh;
            }
        }
        settings.Routes.append(Move(route));
    }
    outSettings = Move(settings);
    return true;
}

TerrainRouteJob RunTerrainRouteJob(TerrainRouteJob job)
{
    job.HasSucceeded = job.IsProposal == true ? ProposeTerrainRoutes(job.Recipe, job.Class, job.Proposal, job.Error)
                                              : SolveTerrainRoutes(job.Recipe, job.Build, job.Error);
    return job;
}
} // namespace ludus::editor
