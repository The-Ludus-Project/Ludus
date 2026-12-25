#pragma once

// Independent reference of the route search. It follows the rules documented in terrain_routes.h with its own height
// lookup, line checks and cost, and settles every state by repeated sweeps instead of a guided search. It shares no
// code with src/terrain_route_search.cpp. See docs/modules/content/terrain.md#roads-and-trails.

#include <ludus/content/terrain/terrain_routes.h>

namespace ludus::content::terrain::tests
{
/// Outcome of the reference.
struct RouteReference final
{
    bool HasRoute = false;
    float64 CostMetres = 0;
};

/// Cheapest route between two samples of a small grid. ProtectedAreas are respected.
[[nodiscard]] RouteReference SolveRouteReference(const TerrainRouteScene& scene,
                                                 const TerrainRouteClass& routeClass,
                                                 uint32 fromSample,
                                                 uint32 toSample);
} // namespace ludus::content::terrain::tests
