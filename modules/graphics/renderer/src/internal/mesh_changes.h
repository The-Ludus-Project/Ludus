#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include "mesh_ranges.h"

namespace ludus::graphics::renderer::internal
{
/// Vertices that one box of KeptMeshBounds covers, and the smallest vertex run that an update writes.
constexpr usize VERTICES_PER_BLOCK = 64;

/// Whether the changes that a mesh lists lead from `revision` to its current content.
[[nodiscard]] bool CanUpdateFrom(const RenderGraphMeshContent& content, uint64 revision) noexcept;
/// Gather the changes newer than `revision` as ascending, separate runs of whole blocks.
/// @param count Elements of the current mesh; the last run ends there.
/// @param blockSize Elements of a block.
/// @param outRuns Replaced on success.
/// @return False without memory or for a range outside the mesh.
[[nodiscard]] bool TryFindChangedRuns(BorrowedView<const RenderGraphMeshRange> ranges,
                                      uint64 revision,
                                      usize count,
                                      usize blockSize,
                                      Array<IndexRange>& outRuns) noexcept;

/// Boxes of each block of VERTICES_PER_BLOCK vertices of an identified mesh, so that a change costs its own blocks.
struct KeptMeshBounds final
{
    uint64 Identity = 0; ///< Zero when nothing is kept.
    uint64 Revision = 0;
    Array<math::Aabb3> Blocks;
};
/// Bounds over every vertex of a static mesh, and empty bounds when one is not finite.
/// @param previousOrNull Boxes of an earlier revision, used when the mesh lists every change since.
/// @param outKept Boxes for the next call, or an empty record for a mesh without an identity or without memory.
[[nodiscard]] math::Aabb3
ComputeKeptBounds(const RenderGraphMesh& mesh, const KeptMeshBounds* previousOrNull, KeptMeshBounds& outKept) noexcept;
} // namespace ludus::graphics::renderer::internal
