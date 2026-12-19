#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/voxel/voxel_grid.h>

/// @file
/// CPU oracle ray query of Ludus::ContentVoxel: cell-by-cell traversal of a VoxelGrid.
///
/// The oracle visits every cell the ray passes through, in order, with no acceleration data. It
/// is the reference that faster traversal (chunk and block descent, empty-space bounds) and GPU
/// providers must match. Thanks to John Amanatides and Andrew Woo, "A Fast Voxel Traversal
/// Algorithm for Ray Tracing", Eurographics 1987, pp. 3–10, for the incremental traversal. Ludus
/// recomputes each boundary distance from the cell index instead of accumulating increments, and
/// steps every axis whose boundary is crossed at the same distance together. Conventions are in
/// docs/modules/content/voxel.md, "Cast rays against the cells".
namespace ludus::content::voxel
{
using foundation::float64;

/// Face of a cell, named by its outward normal.
enum class VoxelFace : uint8
{
    /// No face: the ray started inside the hit cell.
    None,
    NegativeX, ///< The face at x = cell X, normal (-1, 0, 0).
    PositiveX, ///< The face at x = cell X + 1, normal (+1, 0, 0).
    NegativeY, ///< The face at y = cell Y, normal (0, -1, 0).
    PositiveY, ///< The face at y = cell Y + 1, normal (0, +1, 0).
    NegativeZ, ///< The face at z = cell Z, normal (0, 0, -1).
    PositiveZ, ///< The face at z = cell Z + 1, normal (0, 0, +1).
};

/// @brief Ray in the grid's cell space: position = Origin + t * Direction, for t in [0, MaxDistance].
struct VoxelRay final
{
    foundation::math::Vector3d Origin{};    ///< Start, in cell units; finite.
    foundation::math::Vector3d Direction{}; ///< Finite and nonzero; need not be normalized.
    float64 MaxDistance = 0.0;              ///< Largest t to search; zero or positive, may be infinite.
};

/// @brief Closest occupied cell along a ray.
struct VoxelRayHit final
{
    bool IsHit = false;                      ///< Whether an occupied cell was found within MaxDistance.
    uint32 CellX = 0;                        ///< Hit cell X; zero without a hit.
    uint32 CellY = 0;                        ///< Hit cell Y; zero without a hit.
    uint32 CellZ = 0;                        ///< Hit cell Z; zero without a hit.
    uint16 Material = 0;                     ///< Palette index of the hit cell; zero without a hit.
    VoxelFace EnteredFace = VoxelFace::None; ///< Face the ray entered through; None for a start inside.
    float64 Distance = 0.0;                  ///< Ray parameter t of the entry point; zero without a hit.
};

/// @brief Find the first occupied cell along a ray (CPU oracle).
///
/// Visits cells in order of entry. Where the ray crosses an edge or corner, all crossed axes step
/// together, so cells the ray touches only along an edge or at a corner are not visited; the
/// entered face is then the crossed face of the lowest axis, X before Y before Z. A ray lying in a
/// cell face plane belongs to the cells on the plane's positive side. A ray that starts on a face
/// and moves out of a cell belongs to the cell it moves into. Rays that leave the grid or reach
/// MaxDistance without an occupied cell miss.
/// @param grid Valid grid (ValidateVoxelGrid).
/// @param ray Ray in the grid's cell space.
/// @param outHit Receives the closest hit, or a miss; unchanged on failure.
/// @return Success; InvalidArgument for a non-finite origin, a zero or non-finite direction, or a
///         negative or NaN MaxDistance.
[[nodiscard]] VoxelStatus RaycastVoxelCells(const VoxelGrid& grid, const VoxelRay& ray, VoxelRayHit& outHit) noexcept;
} // namespace ludus::content::voxel
