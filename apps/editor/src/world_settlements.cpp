#include "internal/world_settlements.h"

#include "internal/world_terrain.h"
#include "internal/world_terrain_routes.h"

#include <ludus/content/procedural/architecture/building_plan.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/content/terrain/terrain_routes.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/content/terrain/terrain_waterways.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QLineF>
#include <QMap>
#include <QStringList>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace terrain = content::terrain;
namespace procedural = content::procedural;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint16;
using foundation::uint32;
using foundation::usize;
using math::Vector3;
using Lines = QList<QList<Vector3>>;

constexpr float64 LOT_METRES = 12;
constexpr float64 WATER_SETBACK_METRES = 2;
constexpr float32 MAX_GRADE = 0.2F;
constexpr uint16 COTTAGE_WIDTH = 6;
constexpr uint16 TERRACE_WIDTH = 8;
constexpr uint16 FRONT_YARD = 2;
constexpr uint16 ROOM_DEPTH = 3;
constexpr uint16 PLAN_DEPTH = FRONT_YARD + 2 * ROOM_DEPTH;
constexpr uint16 REAR_ROOM = 3;
constexpr float32 HEIGHT_QUANTUM_METRES = 0.001F;
constexpr float32 FLOOR_METRES = 2.5F;
constexpr float32 ROOF_RISE = 1.5F;
constexpr procedural::GenerationCacheLimits FACADE_CACHE{4, 65536};

QPointF ToPoint(math::Vector2 positionMesh)
{
    return {static_cast<float64>(positionMesh.X), static_cast<float64>(positionMesh.Y)};
}

QRectF Expand(const QRectF& rectangle, float64 margin)
{
    return rectangle.adjusted(-margin, -margin, margin, margin);
}

QRectF GetStreet(const SettlementSettings& settings)
{
    const float64 halfWidth = settings.BlockPairs * LOT_METRES;
    const QPointF centre = ToPoint(settings.CentreMesh);
    return {centre.x() - halfWidth,
            centre.y() - settings.StreetRadius,
            2 * halfWidth,
            2 * static_cast<float64>(settings.StreetRadius)};
}

QRectF GetBoundary(const SettlementSettings& settings)
{
    return GetStreet(settings).adjusted(0, -LOT_METRES, 0, LOT_METRES);
}

QRectF GetLot(const SettlementSettings& settings, int32 index)
{
    const QPointF centre = ToPoint(settings.CentreMesh);
    const int32 ring = index / PARCELS_PER_PAIR;
    const bool isNorth = index % PARCELS_PER_PAIR < 2;
    return {centre.x() + (index % 2 == 0 ? -1 - ring : ring) * LOT_METRES,
            centre.y() + (isNorth == true ? -settings.StreetRadius - LOT_METRES : settings.StreetRadius),
            LOT_METRES,
            LOT_METRES};
}

/// Same two triangles as the terrain mesh. The bounds check precedes placement, even for the apron.
Vector3 OnGround(const TerrainBuild& ground, QPointF pointMesh)
{
    const terrain::TerrainFieldGrid& grid = ground.Grid;
    const QList<Vector3>& positions = ground.Mesh.Positions;
    const float32 u = math::Clamp((static_cast<float32>(pointMesh.x()) - positions.first().X) / grid.SpacingXMetres,
                                  0.0F,
                                  static_cast<float32>(grid.Columns - 1));
    const float32 v = math::Clamp((static_cast<float32>(pointMesh.y()) - positions.first().Z) / grid.SpacingZMetres,
                                  0.0F,
                                  static_cast<float32>(grid.Rows - 1));
    const uint32 x = math::Min(static_cast<uint32>(u), grid.Columns - 2);
    const uint32 z = math::Min(static_cast<uint32>(v), grid.Rows - 2);
    const float32 dx = u - static_cast<float32>(x);
    const float32 dz = v - static_cast<float32>(z);
    const uint32 first = z * grid.Columns + x;
    const float32 height = positions[first].Y * (1 - math::Max(dx, dz)) +
                           positions[first + grid.Columns + 1].Y * math::Min(dx, dz) +
                           positions[first + (dx > dz ? 1 : grid.Columns)].Y * math::Abs(dx - dz);
    return {static_cast<float32>(pointMesh.x()), height, static_cast<float32>(pointMesh.y())};
}

void Outline(const TerrainBuild& ground, const QRectF& box, Lines& inoutLines)
{
    inoutLines.append({OnGround(ground, box.topLeft()),
                       OnGround(ground, box.topRight()),
                       OnGround(ground, box.bottomRight()),
                       OnGround(ground, box.bottomLeft()),
                       OnGround(ground, box.topLeft())});
}

bool IsSteep(Vector3 corner, Vector3 alongX, Vector3 alongZ)
{
    const float32 x = (alongX.Y - corner.Y) / (alongX.X - corner.X);
    const float32 z = (alongZ.Y - corner.Y) / (alongZ.Z - corner.Z);
    return x * x + z * z > MAX_GRADE * MAX_GRADE;
}

/// Check whole intersected cells, including thin ridges and wet corners between lot vertices.
QString CheckGround(const TerrainBuild& ground, const TerrainRouteSettings& settings, const QRectF& area)
{
    const QList<Vector3>& positions = ground.Mesh.Positions;
    const terrain::TerrainFieldGrid& grid = ground.Grid;
    if (area.left() < static_cast<float64>(positions.first().X) ||
        area.top() < static_cast<float64>(positions.first().Z) ||
        area.right() > static_cast<float64>(positions.last().X) ||
        area.bottom() > static_cast<float64>(positions.last().Z))
    {
        return QStringLiteral("outside terrain");
    }
    for (const terrain::TerrainProtectedArea& landmark : settings.AreasMesh)
    {
        const QPointF centre = ToPoint(landmark.CentreMetres);
        const QPointF nearest{math::Clamp(centre.x(), area.left(), area.right()),
                              math::Clamp(centre.y(), area.top(), area.bottom())};
        if (QLineF(nearest, centre).length() <= static_cast<float64>(landmark.RadiusMetres))
        {
            return QStringLiteral("protected landmark");
        }
    }
    const QRectF buffer = Expand(area, WATER_SETBACK_METRES);
    const bool hasWater = ground.WaterLevels.IsWet.size() == positions.size();
    const bool hasExclusions = ground.Waterways.Exclusions.size() == positions.size();
    for (uint32 row = 0; row + 1 < grid.Rows; ++row)
    {
        const uint32 start = row * grid.Columns;
        if (static_cast<float64>(positions[start].Z) > buffer.bottom() ||
            static_cast<float64>(positions[start + grid.Columns].Z) < buffer.top())
        {
            continue;
        }
        for (uint32 column = 0; column + 1 < grid.Columns; ++column)
        {
            const uint32 a = start + column;
            const uint32 b = a + 1;
            const uint32 c = a + grid.Columns;
            const uint32 d = c + 1;
            if (static_cast<float64>(positions[a].X) > buffer.right() ||
                static_cast<float64>(positions[d].X) < buffer.left())
            {
                continue;
            }
            const bool isInside = static_cast<float64>(positions[a].X) < area.right() &&
                                  static_cast<float64>(positions[d].X) > area.left() &&
                                  static_cast<float64>(positions[a].Z) < area.bottom() &&
                                  static_cast<float64>(positions[d].Z) > area.top();
            if (hasExclusions == true && isInside == true)
            {
                for (const uint32 sample : {a, b, c, d})
                {
                    if (ground.Waterways.Exclusions[sample] != 0)
                    {
                        return QStringLiteral("water, bank or crossing exclusion");
                    }
                }
            }
            if (hasWater == true)
            {
                for (const uint32 sample : {a, b, c, d})
                {
                    if (ground.WaterLevels.IsWet[sample] != 0 &&
                        ground.WaterLevels.LevelMesh[sample] > positions[sample].Y)
                    {
                        return QStringLiteral("water setback");
                    }
                }
            }
            if (isInside == true && (IsSteep(positions[b], positions[a], positions[d]) == true ||
                                     IsSteep(positions[c], positions[d], positions[a]) == true))
            {
                return QStringLiteral("steep ground");
            }
        }
    }
    return {};
}

struct Corridor final
{
    QLineF Segment;
    float64 Radius = 0;
};

bool HasRoad(const QList<Corridor>& roads, const QRectF& lot)
{
    for (const Corridor& road : roads)
    {
        const QRectF box = Expand(lot, road.Radius);
        if (box.contains(road.Segment.p1()) == true || box.contains(road.Segment.p2()) == true)
        {
            return true;
        }
        for (const QLineF edge : {QLineF(box.topLeft(), box.topRight()),
                                  QLineF(box.topRight(), box.bottomRight()),
                                  QLineF(box.bottomRight(), box.bottomLeft()),
                                  QLineF(box.bottomLeft(), box.topLeft())})
        {
            if (road.Segment.intersects(edge) == QLineF::BoundedIntersection)
            {
                return true;
            }
        }
    }
    return false;
}

struct AccessNetwork final
{
    QList<Corridor> Roads;
    QMap<uint32, QPointF> Gates;
};

AccessNetwork
ReadNetwork(const TerrainRouteSettings& settings, const TerrainBuild& ground, const terrain::TerrainRoutes& routes)
{
    AccessNetwork network;
    const Vector3 origin = ground.Mesh.Positions.first();
    for (const terrain::TerrainRoute& route : routes.Routes)
    {
        if (route.Status != terrain::TerrainRouteEdgeStatus::Routed || route.PointCount < 2)
        {
            continue;
        }
        for (const TerrainPlannedRoute& edge : settings.Routes)
        {
            if (edge.Id != route.Edge)
            {
                continue;
            }
            const float64 radius =
                static_cast<float64>(settings.Classes[static_cast<usize>(edge.Class)].WidthMetres) * 0.5;
            const auto point = [&](uint32 offset) {
                const Vector3 position = routes.PointsMetres[route.FirstPoint + offset];
                return ToPoint({position.X + origin.X, position.Z + origin.Z});
            };
            network.Gates.insert(edge.FromPlace, point(0));
            network.Gates.insert(edge.ToPlace, point(route.PointCount - 1));
            for (uint32 i = 1; i < route.PointCount; ++i)
            {
                network.Roads.append({QLineF(point(i - 1), point(i)), radius});
            }
        }
    }
    return network;
}

/// A parcel-local metre lattice. +Z walks in from the street, mirrored for the north district.
bool FitHouse(const TerrainBuild& ground, uint32 anchor, SettlementParcel& inoutParcel)
{
    const bool isCottage = inoutParcel.Use == ParcelUse::Cottage;
    const uint16 width = isCottage == true ? COTTAGE_WIDTH : TERRACE_WIDTH;
    const uint16 middle = width / 2;
    const uint16 doorX = static_cast<uint16>(middle - 1);
    const QRectF lot = inoutParcel.LotMesh;
    const float64 direction = static_cast<float64>(inoutParcel.PathMesh.last().Z) < lot.center().y() ? 1 : -1;
    const float64 front = direction > 0 ? lot.top() : lot.bottom();
    const auto point = [&](float64 x, float64 z) -> QPointF {
        return {lot.center().x() - middle + x, front + direction * z};
    };
    constexpr usize SAMPLES = PLAN_DEPTH + 1;
    foundation::StaticArray<float32, SAMPLES * SAMPLES> heights{};
    for (uint32 z = 0; z < SAMPLES; ++z)
    {
        for (uint32 x = 0; x < SAMPLES; ++x)
        {
            heights[z * SAMPLES + x] = OnGround(ground, point(x, z)).Y;
        }
    }
    terrain::TerrainTile tile;
    terrain::TerrainTileDescription description;
    description.CellsPerSide = PLAN_DEPTH;
    description.Codec.Encoding = terrain::TerrainHeightEncoding::Signed32;
    description.Codec.QuantumMetres = HEIGHT_QUANTUM_METRES;
    if (terrain::TryCookTerrainTile(description, {SAMPLES, SAMPLES, 1, 1}, heights, 0, 0, tile) !=
        terrain::TerrainTileStatus::Success)
    {
        return false;
    }
    constexpr uint16 REAR = FRONT_YARD + ROOM_DEPTH;
    constexpr usize ROOM_COUNT = 3;
    const foundation::StaticArray<procedural::RoomEnvelope, ROOM_COUNT> rooms{{
        {1, {{doorX, 0}, 2, FRONT_YARD}},
        {2, {{0, FRONT_YARD}, width, ROOM_DEPTH}},
        {REAR_ROOM, {{0, REAR}, width, ROOM_DEPTH}},
    }};
    const foundation::StaticArray<procedural::PlanDoor, 2> doors{{
        {1, {doorX, FRONT_YARD - 1}, {doorX, FRONT_YARD}, {{doorX, FRONT_YARD - 1}, 2, 2}},
        {2, {doorX, REAR - 1}, {doorX, REAR}, {{doorX, REAR - 1}, 2, 2}},
    }};
    procedural::BuildingInput input;
    input.Building = anchor;
    input.Width = width;
    input.Depth = PLAN_DEPTH;
    input.Tiles = {&tile, 1};
    input.Rooms = rooms;
    input.Doors = doors;
    input.Start = {doorX, 0};
    input.Goal = {doorX, PLAN_DEPTH - 1};
    input.Facade.Id = static_cast<uint16>(inoutParcel.Number);
    input.Facade.Entrance = 1;
    input.Facade.LeftWidth = 2;
    input.Facade.RightWidth = 2;
    input.Facade.SharedWindow = isCottage == true ? 1 : 2;
    input.Facade.UpperWindow = input.Facade.SharedWindow;
    procedural::MemoryGenerationCacheStore cache(FACADE_CACHE);
    procedural::BuildingPlan plan;
    if (procedural::TryPlanBuilding(input, cache, plan) != procedural::GenerationStatus::Success)
    {
        return false;
    }
    inoutParcel.BuildingMesh = QRectF(point(0, FRONT_YARD), point(width, PLAN_DEPTH)).normalized();
    Lines& lines = inoutParcel.LinesMesh;
    const float32 base = OnGround(ground, point(middle, FRONT_YARD)).Y;
    const auto vertex = [&](QPointF local, float32 height) -> Vector3 {
        const QPointF position = point(local.x(), local.y());
        return {static_cast<float32>(position.x()), base + height, static_cast<float32>(position.y())};
    };
    constexpr float32 EAVES = 2 * FLOOR_METRES;
    for (const uint16 x : {uint16{0}, width})
    {
        lines.append({vertex(QPointF(x, FRONT_YARD), 0),
                      vertex(QPointF(x, FRONT_YARD), EAVES),
                      vertex(QPointF(x, REAR), EAVES + (isCottage == true ? ROOF_RISE : 0)),
                      vertex(QPointF(x, PLAN_DEPTH), EAVES),
                      vertex(QPointF(x, PLAN_DEPTH), 0),
                      vertex(QPointF(x, FRONT_YARD), 0)});
    }
    for (const uint16 z : {FRONT_YARD, REAR})
    {
        lines.append({vertex(QPointF(0, z), 0), vertex(QPointF(doorX, z), 0)});
        lines.append({vertex(QPointF(doorX + 2, z), 0), vertex(QPointF(width, z), 0)});
    }
    lines.append({vertex(QPointF(0, PLAN_DEPTH), 0), vertex(QPointF(width, PLAN_DEPTH), 0)});
    lines.append({vertex(QPointF(0, PLAN_DEPTH), EAVES), vertex(QPointF(width, PLAN_DEPTH), EAVES)});
    lines.append({vertex(QPointF(0, FRONT_YARD), EAVES), vertex(QPointF(width, FRONT_YARD), EAVES)});
    if (isCottage == true)
    {
        lines.append({vertex(QPointF(0, REAR), EAVES + ROOF_RISE), vertex(QPointF(width, REAR), EAVES + ROOF_RISE)});
    }
    for (const procedural::FacadeSlot& slot : plan.Slots)
    {
        inoutParcel.Modules.append(slot);
        const float64 x = slot.Start.X;
        const float64 end = x + slot.Width;
        const float32 floor = static_cast<float32>(slot.Floor);
        const float32 sill = floor * FLOOR_METRES + 0.5F;
        const float32 lintel = (floor + 1) * FLOOR_METRES - 0.5F;
        lines.append({vertex(QPointF(x + 0.5, FRONT_YARD), sill),
                      vertex(QPointF(end - 0.5, FRONT_YARD), sill),
                      vertex(QPointF(end - 0.5, FRONT_YARD), lintel),
                      vertex(QPointF(x + 0.5, FRONT_YARD), lintel),
                      vertex(QPointF(x + 0.5, FRONT_YARD), sill)});
    }
    lines.append({vertex(QPointF(doorX, FRONT_YARD), 0),
                  vertex(QPointF(doorX, FRONT_YARD), FLOOR_METRES),
                  vertex(QPointF(doorX + 2, FRONT_YARD), FLOOR_METRES),
                  vertex(QPointF(doorX + 2, FRONT_YARD), 0)});
    for (const uint16 x : {doorX, static_cast<uint16>(doorX + 2)})
    {
        lines.append({OnGround(ground, point(x, 0)), vertex(QPointF(x, FRONT_YARD), 0)});
    }
    for (uint16 z = 0; z < PLAN_DEPTH; ++z)
    {
        if (plan.Find({doorX, z})->IsRoute == true)
        {
            inoutParcel.PathMesh.append(vertex(QPointF(middle, z + 0.5), 0));
        }
    }
    return true;
}

bool IsHome(ParcelUse use)
{
    return use == ParcelUse::Cottage || use == ParcelUse::Terrace;
}

QString CheckStreet(const TerrainBuild& ground,
                    const TerrainRouteSettings& settings,
                    const TerrainRoutePlace& place,
                    const AccessNetwork& network)
{
    const QRectF street = GetStreet(place.Settlement);
    for (const TerrainRoutePlace& other : settings.Places)
    {
        if (other.NodeMesh.Id != place.NodeMesh.Id && other.Settlement.IsEnabled == true &&
            GetBoundary(other.Settlement).intersects(GetBoundary(place.Settlement)) == true)
        {
            return QStringLiteral("overlapping boundaries");
        }
    }
    if (network.Gates.contains(place.NodeMesh.Id) == false)
    {
        return QStringLiteral("disconnected · add a viable route");
    }
    if (street.contains(network.Gates.value(place.NodeMesh.Id)) == false)
    {
        return QStringLiteral("disconnected · move gate onto street");
    }
    const QString problem = CheckGround(ground, settings, street);
    return problem.isEmpty() == true ? QString{} : QStringLiteral("disconnected · street on %1").arg(problem);
}

void PlanDistricts(const TerrainRouteSettings& settings,
                   const TerrainBuild& ground,
                   const AccessNetwork& network,
                   const TerrainRoutePlace& place,
                   TerrainRouteReport& inoutReport)
{
    const SettlementSettings& town = place.Settlement;
    SettlementPlan& plan = inoutReport.Settlement;
    plan.BoundaryMesh = GetBoundary(town);
    plan.StreetMesh = GetStreet(town);
    Outline(ground, plan.StreetMesh, inoutReport.LinesMesh);
    const QString streetConflict = CheckStreet(ground, settings, place, network);
    const int32 count = town.BlockPairs * PARCELS_PER_PAIR;
    int32 homes = 0;
    int32 conflicts = 0;
    QStringList reasons;
    // Reserve pinned homes before distributing the remaining demand in stable, inside-out address order.
    for (int32 index = 0; index < MAX_SETTLEMENT_PARCELS; ++index)
    {
        const ParcelUse pin = town.Pins[static_cast<usize>(index)];
        const bool isPinned = pin != ParcelUse::Automatic;
        if (index >= count && isPinned == false)
        {
            continue;
        }
        SettlementParcel parcel;
        parcel.Number = index + 1;
        parcel.LotMesh = GetLot(town, index);
        const bool isNorth = index % PARCELS_PER_PAIR < 2;
        parcel.Use = isPinned == true ? pin : (isNorth == true ? town.North : town.South);
        parcel.Conflict = index >= count ? QStringLiteral("outside boundary") : streetConflict;
        if (parcel.Conflict.isEmpty() == true)
        {
            parcel.Conflict = CheckGround(ground, settings, parcel.LotMesh);
        }
        if (parcel.Conflict.isEmpty() == true && HasRoad(network.Roads, parcel.LotMesh) == true)
        {
            parcel.Conflict = QStringLiteral("route corridor");
        }
        if (parcel.Conflict.isEmpty() == false)
        {
            if (isPinned == true)
            {
                ++conflicts;
                parcel.Conflict.prepend(QStringLiteral("pin conflict · "));
            }
            if (reasons.contains(parcel.Conflict) == false)
            {
                reasons.append(parcel.Conflict);
            }
            parcel.Use = ParcelUse::Vacant;
        }
        else if (isPinned == true && IsHome(pin) == true)
        {
            ++homes;
        }
        plan.Parcels.append(foundation::Move(parcel));
    }
    for (SettlementParcel& parcel : plan.Parcels)
    {
        const QRectF lot = parcel.LotMesh;
        Outline(ground, lot, parcel.LinesMesh);
        if (parcel.Conflict.isEmpty() == false)
        {
            parcel.LinesMesh.append({OnGround(ground, lot.topLeft()), OnGround(ground, lot.bottomRight())});
            parcel.LinesMesh.append({OnGround(ground, lot.bottomLeft()), OnGround(ground, lot.topRight())});
            continue;
        }
        if (IsHome(parcel.Use) == true && town.Pins[static_cast<usize>(parcel.Number - 1)] == ParcelUse::Automatic)
        {
            if (homes >= town.Homes)
            {
                parcel.Use = ParcelUse::Vacant;
                continue;
            }
            ++homes;
        }
        if (parcel.Use == ParcelUse::Vacant)
        {
            continue;
        }
        const QPointF gate = network.Gates.value(place.NodeMesh.Id);
        const float64 x = lot.center().x();
        const float64 z = plan.StreetMesh.center().y();
        const float64 frontage = lot.center().y() < z ? lot.bottom() : lot.top();
        parcel.PathMesh = {OnGround(ground, gate),
                           OnGround(ground, {gate.x(), z}),
                           OnGround(ground, {x, z}),
                           OnGround(ground, {x, frontage})};
        if (IsHome(parcel.Use) == true)
        {
            if (FitHouse(ground, place.NodeMesh.Id, parcel) == false)
            {
                parcel.Conflict = QStringLiteral("building plan failed · change style");
                reasons.append(parcel.Conflict);
                parcel.Use = ParcelUse::Vacant;
                parcel.PathMesh.clear();
                --homes;
            }
        }
        else if (parcel.Use == ParcelUse::Farm)
        {
            for (int32 offset = 2; offset < LOT_METRES; offset += 2)
            {
                const float64 row = lot.left() + offset;
                parcel.LinesMesh.append(
                    {OnGround(ground, {row, lot.top() + 1}), OnGround(ground, {row, lot.bottom() - 1})});
            }
        }
        else
        {
            Outline(ground, Expand(lot, -2), parcel.LinesMesh);
        }
    }
    plan.MissingHomes = math::Max(0, town.Homes - homes);
    plan.Summary =
        QStringLiteral("%1 homes · %2 unfilled · %3 pin conflicts").arg(homes).arg(plan.MissingHomes).arg(conflicts);
    if (reasons.isEmpty() == false)
    {
        plan.Summary += QStringLiteral(" · ") + reasons.first();
    }
    else if (plan.MissingHomes > 0)
    {
        plan.Summary += QStringLiteral(" · add blocks or release pins");
    }
    inoutReport.Text = plan.Summary;
    if (reasons.isEmpty() == false)
    {
        inoutReport.Text += QStringLiteral("\n%1. Move the boundary, repair access or release a pin.")
                                .arg(reasons.join(QStringLiteral(", ")));
    }
    for (const SettlementParcel& parcel : plan.Parcels)
    {
        inoutReport.LinesMesh.append(parcel.LinesMesh);
    }
}
} // namespace

void PlanSettlements(const TerrainRouteSettings& settings,
                     const TerrainBuild& ground,
                     const terrain::TerrainRoutes& routes,
                     TerrainRouteBuild& inoutBuild)
{
    AccessNetwork network;
    bool hasNetwork = false;
    for (const TerrainRoutePlace& place : settings.Places)
    {
        if (place.Settlement.IsEnabled == false)
        {
            continue;
        }
        if (hasNetwork == false)
        {
            network = ReadNetwork(settings, ground, routes);
            hasNetwork = true;
        }
        for (TerrainRouteReport& report : inoutBuild.Reports)
        {
            if (report.Id == place.NodeMesh.Id)
            {
                PlanDistricts(settings, ground, network, place, report);
                break;
            }
        }
    }
}
} // namespace ludus::editor
