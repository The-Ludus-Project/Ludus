#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include "mesh_ranges.h"
#include "terrain_normals.h"

namespace ludus::graphics::renderer::internal
{
/// Runs of a mesh that renderer meshes and their boxes replace together. Element numbers count vertices or indices.
struct MeshUpdate final
{
    MeshDescription Geometry;                ///< The whole current mesh.
    math::Aabb3 BoundsMesh;                  ///< Bounds of every vertex.
    BorrowedView<const IndexRange> Vertices; ///< Changed vertices, ascending and separate.
    BorrowedView<const IndexRange> Indices; ///< Changed indices, ascending, each starting a block of INDICES_PER_BLOCK.
};

/// Whether vertices [run.First, run.End) hold values that a mesh admits. Tangents need normals.
[[nodiscard]] bool AreVerticesValid(const MeshDescription& mesh, IndexRange run) noexcept;
/// Whether indices [run.First, run.End) name vertices of the mesh.
[[nodiscard]] bool AreIndicesValid(const MeshDescription& mesh, IndexRange run) noexcept;
/// Convert valid vertices [run.First, run.End) to the raster stream's layout.
/// @param outVertices Receives one record per vertex of the run.
void WriteVertices(const MeshDescription& mesh, IndexRange run, BorrowedView<Vertex> outVertices) noexcept;
/// Bounds of positions [run.First, run.End).
[[nodiscard]] math::Aabb3 ComputePositionBounds(const math::Vector3* positions, IndexRange run) noexcept;
/// Recompute the boxes of the changed index runs, or all of them when the number of blocks crosses the limits of
/// BuildBlockBounds. The table is empty when it does not fit the budget.
void UpdateBlockBounds(const MeshUpdate& update, BlockBudget budget, Array<math::Aabb3>& inoutBlocks) noexcept;
} // namespace ludus::graphics::renderer::internal
