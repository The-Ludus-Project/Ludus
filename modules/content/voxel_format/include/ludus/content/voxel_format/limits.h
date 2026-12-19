#pragma once

#include <ludus/foundation/base/types.h>

/// @file
/// Admission limits for LUVOX cooked voxel assets (Ludus::VoxelFormat).
///
/// These constants are the single owner of voxel grid admission policy
/// (AGENTS.md, "Admission limits have one owner per policy";
/// docs/architecture/content-resources.md, "Limit ownership"). The source parser, the
/// MagicaVoxel importer, the cooker and the validating reader in Ludus::ContentVoxel reuse
/// them. Encoded input sizes (source text and `.vox` bytes) have their own owner in
/// ContentVoxel; decoded cell, palette and record counts are set here.
namespace ludus::content::voxel_format
{
using foundation::uint32;
using foundation::usize;

/// Cells along one edge of a block, and blocks along one edge of a chunk.
inline constexpr uint32 BLOCK_EDGE_CELLS = 4;
/// Cells in one block (BLOCK_EDGE_CELLS cubed), and block references in one chunk.
inline constexpr uint32 BLOCK_CELLS = BLOCK_EDGE_CELLS * BLOCK_EDGE_CELLS * BLOCK_EDGE_CELLS;
/// Cells along one edge of a chunk.
inline constexpr uint32 CHUNK_EDGE_CELLS = BLOCK_EDGE_CELLS * BLOCK_EDGE_CELLS;

/// Longest grid edge in cells.
inline constexpr uint32 MAX_GRID_EDGE_CELLS = 2048;
/// Most cells in one grid (decoded-count ceiling; 64 MiB of 16-bit cells).
inline constexpr uint32 MAX_GRID_CELLS = uint32{1} << 25;
/// Most chunks in one grid; bounds the chunk directory.
inline constexpr uint32 MAX_CHUNKS = uint32{1} << 16;
/// Most distinct mixed blocks in one cooked asset; bounds the block table.
inline constexpr uint32 MAX_BLOCKS = uint32{1} << 21;

/// Distinct values of a 16-bit palette index.
inline constexpr uint32 UINT16_VALUE_COUNT = uint32{1} << 16;
/// Most palette entries; entries hold indices 1..MAX_PALETTE_ENTRIES and index 0 is the empty cell.
inline constexpr uint32 MAX_PALETTE_ENTRIES = UINT16_VALUE_COUNT - 1;

/// Smallest cell edge, in micrometres.
inline constexpr uint32 MIN_CELL_SIZE_MICROMETRES = 1;
/// Largest cell edge, in micrometres (one kilometre).
inline constexpr uint32 MAX_CELL_SIZE_MICROMETRES = 1000000000;

/// Largest palette emission, in nits (cd/m²).
inline constexpr foundation::float32 MAX_EMISSION_NITS = 10000.0F;

static_assert(MAX_GRID_CELLS / BLOCK_CELLS <= MAX_BLOCKS, "a grid of distinct blocks fits the block table");
static_assert(usize{MAX_GRID_EDGE_CELLS} * MAX_GRID_EDGE_CELLS <= MAX_GRID_CELLS,
              "a one-cell-thick grid of the longest edges is admissible");
} // namespace ludus::content::voxel_format
