#pragma once

#include "internal/world_settlements.h"

#include <ludus/content/terrain/terrain_routes.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QList>
#include <QString>

// Roads and trails planned on World terrain: the saved anchors, junctions, routes and protected areas, their solve
// through Ludus::ContentTerrain and the changes that would admit a refused route. Planning never changes the ground.
// See docs/architecture/world-building.md#routes-and-settlements.

namespace ludus::editor
{
/// Optional recipe payload with the planned routes. It never changes the terrain's mesh, surface or water.
inline constexpr QLatin1StringView TERRAIN_ROUTES_FIELD("routes");
/// Largest authored radius of a protected area in metres.
inline constexpr foundation::float64 MAX_TERRAIN_PROTECTED_RADIUS_METRES = 128;
/// Longest name of an anchor or junction, in UTF-16 units.
inline constexpr qsizetype MAX_TERRAIN_ROUTE_NAME_LENGTH = 64;

/// Classes a route can use; values index TerrainRouteSettings::Classes.
enum class TerrainRouteClassKind : foundation::uint8
{
    Road,
    Trail,
};
inline constexpr foundation::usize TERRAIN_ROUTE_CLASS_COUNT = 2;

/// A place routes connect.
struct TerrainRoutePlace final
{
    /// Identity, kind, lock and position. PositionMetres holds terrain-local coordinates here.
    content::terrain::TerrainRouteNode NodeMesh;
    /// Author's name; empty shows the kind and ID.
    QString Name;
    /// Optional districts around this access anchor, independent of its position.
    SettlementSettings Settlement;
};

/// A route between two places.
struct TerrainPlannedRoute final
{
    /// Stable identity, shared with the places' number range.
    foundation::uint32 Id = content::terrain::TERRAIN_ROUTE_NONE;
    /// ID of the first place.
    foundation::uint32 FromPlace = content::terrain::TERRAIN_ROUTE_NONE;
    /// ID of the second place.
    foundation::uint32 ToPlace = content::terrain::TERRAIN_ROUTE_NONE;
    /// Rules the route follows.
    TerrainRouteClassKind Class = TerrainRouteClassKind::Road;
    /// Whether a new proposal keeps the route. Waypoints also keep it.
    bool IsLocked = false;
    /// Authored spline points in terrain-local (X, Z), from FromPlace to ToPlace.
    QList<foundation::math::Vector2> WaypointsMesh;
};

/// Planned routes in terrain-local metres; positions are (X, Z).
struct TerrainRouteSettings final
{
    /// Anchors and junctions.
    QList<TerrainRoutePlace> Places;
    /// Routes between them.
    QList<TerrainPlannedRoute> Routes;
    /// CentreMetres holds terrain-local coordinates here.
    QList<content::terrain::TerrainProtectedArea> AreasMesh;
    /// Rules per TerrainRouteClassKind.
    foundation::StaticArray<content::terrain::TerrainRouteClass, TERRAIN_ROUTE_CLASS_COUNT> Classes{
        content::terrain::MakeTerrainRoadClass(),
        content::terrain::MakeTerrainTrailClass()};
    /// First unused ID. IDs of removed places and routes are never used again.
    foundation::uint32 NextId = 1;
};

/// One change that would admit a refused route.
struct TerrainRouteRepair final
{
    /// Settings with the change applied.
    TerrainRouteSettings Settings;
    /// Menu text naming the change, for example "Allow 22.4 % grades on roads".
    QString Action;
    /// What the change does to the authored data, for the confirmation.
    QString Consequence;
};

/// What the solve found for one route or place, for the panel and the viewport.
struct TerrainRouteReport final
{
    /// ID of the route or place.
    foundation::uint32 Id = content::terrain::TERRAIN_ROUTE_NONE;
    /// Short state for the list, for example "142 m" or "no route"; empty for places.
    QString State;
    SettlementPlan Settlement;
    /// Measurements, crossings, broken rules and alternatives; empty for places.
    QString Text;
    /// Changes that would each admit the route.
    QList<TerrainRouteRepair> Repairs;
    /// Lines that always show, in terrain-local space.
    QList<QList<foundation::math::Vector3>> LinesMesh;
    /// Further lines while the entry is selected: the width of a route, or a second outline of a place.
    QList<QList<foundation::math::Vector3>> SelectedLinesMesh;
};

/// Results of one solve.
struct TerrainRouteBuild final
{
    /// One entry per route and place.
    QList<TerrainRouteReport> Reports;
    /// Outlines of the protected areas on the ground.
    QList<QList<foundation::math::Vector3>> AreaLinesMesh;
    /// Connectivity, unverified crossings, refused routes and search work of the whole network.
    QString Summary;
};

/// Read the recipe's payload. A recipe without one yields the defaults and true.
/// @param outError The entry to change and its range on failure, which preserves outSettings.
[[nodiscard]] bool ReadTerrainRoutes(const QJsonObject& recipe, TerrainRouteSettings& outSettings, QString& outError);

/// Store settings in the recipe and update its version.
void WriteTerrainRoutes(const TerrainRouteSettings& settings, QJsonObject& inoutRecipe);

/// Remove places, routes and protected areas that a footprint smaller than previous leaves outside. A route goes with
/// either of its places or with any of its waypoints. Returns the count for commit confirmation.
[[nodiscard]] qsizetype RemoveClippedTerrainRoutes(const QJsonObject& previous, QJsonObject& inoutRecipe);

/// Names and IDs of committed settlements that applying the candidate would remove, including by clipping.
[[nodiscard]] QString DescribeRemovedSettlements(const QJsonObject& previous, const QJsonObject& candidate);

/// Remove a place together with the routes that end there.
void RemoveTerrainRoutePlace(foundation::uint32 id, TerrainRouteSettings& inoutSettings);

/// Name of a place, or its kind and ID while it has none; "?" for an unknown ID.
[[nodiscard]] QString DescribeTerrainRoutePlace(const TerrainRouteSettings& settings, foundation::uint32 id);

/// Derive every planned route on a recipe's finished ground and water. Safe on a worker thread.
/// @param outError The cause and the next step on failure, which preserves outBuild. A route that cannot be built is a
/// report, not a failure.
[[nodiscard]] bool SolveTerrainRoutes(const QJsonObject& recipe, TerrainRouteBuild& outBuild, QString& outError);

/// Propose junctions and routes that connect every anchor of a recipe. Safe on a worker thread.
/// @param kind Class of new routes.
/// @param outSettings Kept entries unchanged and in their order, then the new ones; written only on success.
/// @param outError The cause and the next step on failure.
[[nodiscard]] bool ProposeTerrainRoutes(const QJsonObject& recipe,
                                        TerrainRouteClassKind kind,
                                        TerrainRouteSettings& outSettings,
                                        QString& outError);

/// One solve or proposal, computed away from the panel from a copy of the ready recipe.
struct TerrainRouteJob final
{
    QJsonObject Recipe;
    /// Result of a solve.
    TerrainRouteBuild Build;
    /// Result of a proposal.
    TerrainRouteSettings Proposal;
    /// The cause and the next step when HasSucceeded is false.
    QString Error;
    /// Class of the proposal's new routes.
    TerrainRouteClassKind Class = TerrainRouteClassKind::Road;
    /// Propose a network instead of solving the current one.
    bool IsProposal = false;
    bool HasSucceeded = false;
};

/// Run a job to completion and return it with its result. Safe on a worker thread.
[[nodiscard]] TerrainRouteJob RunTerrainRouteJob(TerrainRouteJob job);
} // namespace ludus::editor
