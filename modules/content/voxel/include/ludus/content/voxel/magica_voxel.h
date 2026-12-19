#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/voxel/voxel_grid.h>

/// @file
/// MagicaVoxel `.vox` importer of Ludus::ContentVoxel.
///
/// Thanks to ephtracy for MagicaVoxel and its published file format description, "MagicaVoxel
/// File Format" (vox file format, versions 150 and 200),
/// https://github.com/ephtracy/voxel-model/blob/master/MagicaVoxel-file-format-vox.txt. This
/// importer reads the RIFF-style chunk layout, the SIZE, XYZI and RGBA chunks and the rule that
/// palette entry i - 1 colors index i; it skips the scene-graph, layer, material and camera
/// chunks. The mapping and limits are in docs/modules/content/voxel.md, "Import a MagicaVoxel file".
namespace ludus::content::voxel
{
/// Largest admitted `.vox` file in bytes (encoded-input ceiling).
inline constexpr usize MAX_MAGICA_VOXEL_BYTES = usize{64} << 20;
/// Oldest `.vox` version the importer reads.
inline constexpr uint32 MAGICA_VOXEL_VERSION_150 = 150;
/// Newest `.vox` version the importer reads.
inline constexpr uint32 MAGICA_VOXEL_VERSION_200 = 200;

/// @brief Import a single-model MagicaVoxel file into a valid grid.
///
/// MagicaVoxel is Z-up; voxel (x, y, z) becomes Ludus cell (x, z, SizeY - 1 - y) of a grid of size
/// (SizeX, SizeZ, SizeY): a quarter turn about X, so no axis is mirrored. The palette keeps entries 1..N, where N is
/// the highest index any voxel uses; each entry takes the RGBA chunk's red, green and blue and the
/// VoxelMaterial defaults for roughness, metallic and emission. Alpha and MATL chunks are ignored,
/// and a model's scene-graph transform is not applied.
///
/// Rejects a file over MAX_MAGICA_VOXEL_BYTES, a bad magic, a version other than 150 or 200,
/// chunks that overrun their parent, trailing bytes, more than one model, a missing or repeated
/// SIZE, XYZI or RGBA chunk, a size outside the grid limits, a voxel outside the model or with
/// index 0, and two voxels in one cell.
/// @param bytes Complete file contents.
/// @param cellSizeMicrometres Cell edge to record, in [MIN_CELL_SIZE_MICROMETRES, MAX_CELL_SIZE_MICROMETRES].
/// @param outGrid Receives the grid on success; unchanged on failure.
/// @return Success, or the first failure with its chunk name and byte offset.
[[nodiscard]] VoxelResult TryImportMagicaVoxel(foundation::BorrowedView<const uint8> bytes,
                                               uint32 cellSizeMicrometres,
                                               VoxelGrid& outGrid) noexcept;
} // namespace ludus::content::voxel
