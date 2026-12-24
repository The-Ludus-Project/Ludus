#pragma once

// Shoreline tracing over the terrain's triangles, used by the waterway solver (terrain_waterways.cpp).

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_waterways.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::content::terrain::internal
{
/// Trace every lake's shorelines into ShorePointsMetres and ShoreLoops.
///
/// Adjacent lake samples must belong to one lake, which holds for the pools of a drained surface.
/// @param grid A valid grid.
/// @param groundMetres Carved ground, one value per sample.
/// @param lakeOfSample Index into inoutWaterways.Lakes, or TERRAIN_WATERWAY_NONE, one value per sample.
/// @param inoutWaterways Reads Lakes; appends to the empty shore arrays.
/// @return False when storage could not be allocated; the shore arrays then hold a partial result.
[[nodiscard]] bool TryTraceTerrainShores(const TerrainFieldGrid& grid,
                                         foundation::BorrowedView<const float32> groundMetres,
                                         foundation::BorrowedView<const uint32> lakeOfSample,
                                         TerrainWaterways& inoutWaterways) noexcept;
} // namespace ludus::content::terrain::internal
