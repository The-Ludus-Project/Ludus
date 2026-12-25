#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/voxel/voxel_grid.h>

/// @file
/// Chunk mesh product of Ludus::ContentVoxel: the exposed faces of one 16³-cell chunk as triangles.
///
/// Raster drawing, triangle ray tracing and collision consume this product; native traversal reads the
/// cells instead. Both derive from the same grid, so a ray that meets a face away from its edges must find
/// the same face and palette index in each (RaycastVoxelCells is the oracle). One chunk builds without
/// its neighbours' meshes, so an edit rebuilds only the chunks whose faces it touches. The design is in
/// docs/architecture/voxel-worlds.md, "Draw and collide"; the layout is in docs/modules/content/voxel.md,
/// "Build chunk meshes".
namespace ludus::content::voxel
{
/// @brief Position of a chunk in its grid, in chunks of voxel_format::CHUNK_EDGE_CELLS cells.
struct VoxelChunkCoordinate final
{
    uint32 X = 0; ///< Chunk along X; covers cells [16 X, 16 X + 16).
    uint32 Y = 0; ///< Chunk along Y.
    uint32 Z = 0; ///< Chunk along Z.
};

/// @brief One corner of an exposed face.
struct VoxelMeshVertex final
{
    /// Corner in the grid's cell space, so always a whole number of cells; scale by the cell size for metres.
    foundation::math::Vector3 PositionGrid{};
    /// Outward unit normal of the face, along one axis.
    foundation::math::Vector3 NormalGrid{};
    /// Texture coordinate in cells, V down: one repeat of a texture covers one cell face, continuously
    /// across coplanar faces. Side faces keep +Y up; U × up is the outward normal, so no face is mirrored.
    foundation::math::Vector2 Uv{};
};

/// @brief Run of triangles that share one palette material.
struct VoxelMeshSection final
{
    uint16 Material = 0;   ///< Palette index of every face in the run; nonzero.
    uint32 FirstIndex = 0; ///< First entry in VoxelChunkMesh::Indices.
    uint32 IndexCount = 0; ///< Entries in the run: VOXEL_FACE_INDEX_COUNT per face.
};

/// Triangle indices of one exposed face: two triangles.
inline constexpr uint32 VOXEL_FACE_INDEX_COUNT = 6;
/// Corners of one exposed face.
inline constexpr uint32 VOXEL_FACE_CORNER_COUNT = 4;

/// @brief Triangle mesh of one chunk's exposed faces; empty when the chunk exposes none.
///
/// Each exposed cell face is two triangles, counter-clockwise seen from outside the cell. Faces are not
/// merged across cells: every corner lies on the cell lattice and is shared exactly, so neither
/// rasterization nor ray tracing meets a T-junction. Coplanar faces with the same normal share corners.
struct VoxelChunkMesh final
{
    foundation::Array<VoxelMeshVertex> Vertices;  ///< Distinct face corners.
    foundation::Array<uint32> Indices;            ///< Triangle list into Vertices, grouped by section.
    foundation::Array<VoxelMeshSection> Sections; ///< One run per material used, in ascending palette index.
};

/// @brief Number of chunks along each axis of a grid.
/// @pre `grid` is valid (ValidateVoxelGrid).
[[nodiscard]] VoxelChunkCoordinate GetVoxelChunkCounts(const VoxelGrid& grid) noexcept;

/// @brief Build the triangle mesh of one chunk's exposed faces.
///
/// A face is exposed when its cell is filled and the cell across the face is empty; cells outside the grid
/// count as empty, and the cell across may lie in a neighbouring chunk. Faces between two filled cells
/// are never emitted, whatever their materials. The output depends only on the chunk's cells and the
/// cells one step outside it, and equal cells give equal output on every host.
/// @param grid Valid grid (ValidateVoxelGrid).
/// @param chunk Chunk to build, below GetVoxelChunkCounts on each axis.
/// @param outMesh Receives the mesh; unchanged on failure.
/// @return Success; InvalidArgument for a chunk outside the grid; AllocationFailed.
[[nodiscard]] VoxelResult
TryBuildVoxelChunkMesh(const VoxelGrid& grid, const VoxelChunkCoordinate& chunk, VoxelChunkMesh& outMesh) noexcept;
} // namespace ludus::content::voxel
