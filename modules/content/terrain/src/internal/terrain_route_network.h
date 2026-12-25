#pragma once

// Input checks and lookups shared by the route solver (terrain_routes.cpp) and the network proposal
// (terrain_route_proposal.cpp).

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_routes.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::content::terrain::internal
{
/// Check everything both operations require of their inputs.
[[nodiscard]] TerrainRouteStatus ValidateRouteInputs(const TerrainRouteScene& scene,
                                                     const TerrainRouteNetworkView& network,
                                                     uint32 maximumSearchStates) noexcept;

/// Index of a node by ID; the number of nodes when it is missing.
[[nodiscard]] usize FindRouteNode(foundation::BorrowedView<const TerrainRouteNode> nodes, uint32 id) noexcept;
} // namespace ludus::content::terrain::internal
