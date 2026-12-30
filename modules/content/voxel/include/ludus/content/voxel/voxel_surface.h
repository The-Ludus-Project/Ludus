#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_grid.h>

/// @file
/// Draw inputs of a voxel grid: one mesh per palette material over every chunk, and the palette entry's
/// metallic-roughness surface. The Editor and the Play runtime draw an edited grid from these, so a palette index
/// looks the same in both. See docs/modules/content/voxel.md, "Build chunk meshes".
namespace ludus::content::voxel
{
/// @brief Linear metallic-roughness surface of one palette entry.
struct VoxelSurface final
{
    foundation::math::Vector3 BaseColor{};    ///< Linear Rec. 709 reflectance in [0, 1].
    foundation::math::Vector3 EmissionNits{}; ///< Linear Rec. 709 emission whose luminance is the entry's nits.
    float32 Roughness = 1.0F;                 ///< Perceptual roughness in [0, 1].
    float32 Metallic = 0.0F;                  ///< Metalness in [0, 1].
};

/// @brief Convert a palette entry to its linear surface. Emission takes the tint of the base color; black emits white.
/// @param material Palette entry.
/// @return The linear surface.
[[nodiscard]] VoxelSurface ResolveVoxelSurface(const VoxelMaterial& material) noexcept;

/// @brief Every exposed face of one palette material, as an indexed triangle list.
struct VoxelMaterialMesh final
{
    uint16 Material = 0;                                       ///< Palette index; nonzero.
    foundation::Array<foundation::math::Vector3> PositionGrid; ///< Corners in cells; scale by the cell size for metres.
    foundation::Array<foundation::math::Vector3> NormalGrid;   ///< Outward unit normal of each corner's face.
    foundation::Array<foundation::math::Vector2> Uv;           ///< Texture coordinate of each corner, in cells.
    foundation::Array<uint32> Indices;                         ///< Triangles into the arrays above.
};

/// @brief Merge the chunk meshes of a grid into one mesh per palette material that has an exposed face.
/// @param cache Chunk meshes of the grid.
/// @param outMeshes Replaced on success, in the order the chunks first use each material; empty for a grid without
/// faces. Unchanged on failure.
/// @return False when storage runs out or a mesh would exceed 32-bit indices.
[[nodiscard]] bool TryBuildVoxelMaterialMeshes(const VoxelChunkMeshCache& cache,
                                               foundation::Array<VoxelMaterialMesh>& outMeshes) noexcept;
} // namespace ludus::content::voxel
