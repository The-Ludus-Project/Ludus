#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/voxel_format/limits.h>

#include <string_view>

/// @file
/// LUVOX cooked voxel asset format (Ludus::VoxelFormat).
///
/// This header is the single wire contract between the voxel cooker and the validating reader
/// in Ludus::ContentVoxel and every later runtime consumer. It is owned by neither side and
/// depends on nothing but FoundationBase. The design is in docs/architecture/voxel-worlds.md,
/// "Data model"; the module guide is docs/modules/content/voxel.md.
///
/// A cooked asset is little-endian and tightly packed, in this order:
///
///   1. A HEADER_BYTES header: magic, format version, cell size, grid size and the three
///      table counts.
///   2. PaletteCount palette records (PALETTE_RECORD_BYTES each) for indices 1..PaletteCount.
///   3. One chunk record (CHUNK_RECORD_BYTES each) per chunk of the grid, X fastest, then Y,
///      then Z. A grid of SizeX cells holds ceil(SizeX / CHUNK_EDGE_CELLS) chunks along X.
///   4. MixedChunkCount runs of BLOCK_CELLS block references (BLOCK_REFERENCE_BYTES each), one
///      run per mixed chunk in directory order. Within a run, block X is fastest, then Y, then Z.
///   5. BlockCount block records (BLOCK_RECORD_BYTES each): BLOCK_CELLS 16-bit palette indices,
///      cell X fastest, then Y, then Z.
///
/// Every field is serialized individually at the offsets below, derived from field widths
/// rather than host structs, so host endianness and padding never reach files.
///
/// Version 1 assets are canonical: equal cells, palette and cell size encode to equal bytes.
///
/// - Cell (x, y, z) covers [x, x + 1) x [y, y + 1) x [z, z + 1) in cell units, right-handed and
///   +Y up. Cells outside [0, Size) on any axis are empty.
/// - A chunk or block is Empty when all its cells are empty, Uniform when all are the same
///   nonzero index, and Mixed otherwise. Cells outside the grid count as empty, so a Uniform
///   chunk or block lies wholly inside the grid.
/// - Mixed chunks are numbered from zero in directory order. A chunk record stores its number.
/// - Mixed blocks with equal cells are stored once. Block numbers are assigned in order of
///   first reference, following the reference runs in order, so the first reference to a new
///   block names the next unused number.
/// - Every stored index is at most PaletteCount.
namespace ludus::content::voxel_format
{
using foundation::uint16;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

/// Eight-byte file magic, including the trailing NUL.
inline constexpr std::string_view MAGIC{"LUVOX01\0", 8};
/// Version 1: the first cooked voxel layout.
inline constexpr uint32 FORMAT_VERSION_1 = 1;
/// Version produced by the current cooker.
inline constexpr uint32 CURRENT_FORMAT_VERSION = FORMAT_VERSION_1;

/// Palette index of an empty cell.
inline constexpr uint16 EMPTY_CELL = 0;
/// Cell size units in one metre: cell sizes are stored in micrometres.
inline constexpr uint32 CELL_SIZE_UNITS_PER_METRE = 1000000;

/// Header field: MAGIC.size() bytes.
inline constexpr usize MAGIC_OFFSET = 0;
/// Header field: uint32 format version.
inline constexpr usize FORMAT_VERSION_OFFSET = MAGIC_OFFSET + MAGIC.size();
/// Header field: uint32 cell edge in micrometres, MIN_CELL_SIZE_MICROMETRES..MAX_CELL_SIZE_MICROMETRES.
inline constexpr usize CELL_SIZE_OFFSET = FORMAT_VERSION_OFFSET + sizeof(uint32);
/// Header field: uint32 grid size along X in cells, 1..MAX_GRID_EDGE_CELLS.
inline constexpr usize SIZE_X_OFFSET = CELL_SIZE_OFFSET + sizeof(uint32);
/// Header field: uint32 grid size along Y in cells, 1..MAX_GRID_EDGE_CELLS.
inline constexpr usize SIZE_Y_OFFSET = SIZE_X_OFFSET + sizeof(uint32);
/// Header field: uint32 grid size along Z in cells, 1..MAX_GRID_EDGE_CELLS.
inline constexpr usize SIZE_Z_OFFSET = SIZE_Y_OFFSET + sizeof(uint32);
/// Header field: uint32 palette entry count, 0..MAX_PALETTE_ENTRIES.
inline constexpr usize PALETTE_COUNT_OFFSET = SIZE_Z_OFFSET + sizeof(uint32);
/// Header field: uint32 mixed chunk count, at most the chunk count.
inline constexpr usize MIXED_CHUNK_COUNT_OFFSET = PALETTE_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 stored block count, at most MAX_BLOCKS.
inline constexpr usize BLOCK_COUNT_OFFSET = MIXED_CHUNK_COUNT_OFFSET + sizeof(uint32);
/// Header size; the palette table starts here.
inline constexpr usize HEADER_BYTES = BLOCK_COUNT_OFFSET + sizeof(uint32);

/// Palette field: uint8 base color red, sRGB encoded.
inline constexpr usize PALETTE_RED_FIELD = 0;
/// Palette field: uint8 base color green, sRGB encoded.
inline constexpr usize PALETTE_GREEN_FIELD = PALETTE_RED_FIELD + sizeof(uint8);
/// Palette field: uint8 base color blue, sRGB encoded.
inline constexpr usize PALETTE_BLUE_FIELD = PALETTE_GREEN_FIELD + sizeof(uint8);
/// Palette field: uint8 perceptual roughness, UNORM_MAXIMUM is one.
inline constexpr usize PALETTE_ROUGHNESS_FIELD = PALETTE_BLUE_FIELD + sizeof(uint8);
/// Palette field: uint8 metalness, UNORM_MAXIMUM is one.
inline constexpr usize PALETTE_METALLIC_FIELD = PALETTE_ROUGHNESS_FIELD + sizeof(uint8);
/// Palette field: IEEE binary32 emission in nits, finite and in [0, MAX_EMISSION_NITS]; positive zero when unlit.
inline constexpr usize PALETTE_EMISSION_FIELD = PALETTE_METALLIC_FIELD + sizeof(uint8);
/// Size of one palette record.
inline constexpr usize PALETTE_RECORD_BYTES = PALETTE_EMISSION_FIELD + sizeof(uint32);

/// Largest value of an 8-bit unorm palette field; it encodes one.
inline constexpr uint32 UNORM_MAXIMUM = 255;

/// Kind of a chunk or block. Records store it in a uint16 field; values above Mixed are invalid.
enum class VoxelNodeKind : uint8
{
    /// Every cell is empty.
    Empty = 0,
    /// Every cell holds the record's nonzero palette index.
    Uniform = 1,
    /// Cells differ; the record names its children.
    Mixed = 2,
};

/// Chunk field: uint16 VoxelNodeKind.
inline constexpr usize CHUNK_KIND_FIELD = 0;
/// Chunk field: uint16 palette index of a Uniform chunk; zero otherwise.
inline constexpr usize CHUNK_MATERIAL_FIELD = CHUNK_KIND_FIELD + sizeof(uint16);
/// Chunk field: uint32 mixed chunk number of a Mixed chunk; zero otherwise.
inline constexpr usize CHUNK_MIXED_INDEX_FIELD = CHUNK_MATERIAL_FIELD + sizeof(uint16);
/// Size of one chunk record.
inline constexpr usize CHUNK_RECORD_BYTES = CHUNK_MIXED_INDEX_FIELD + sizeof(uint32);

/// Block reference field: uint16 VoxelNodeKind.
inline constexpr usize BLOCK_REFERENCE_KIND_FIELD = 0;
/// Block reference field: uint16 palette index of a Uniform block; zero otherwise.
inline constexpr usize BLOCK_REFERENCE_MATERIAL_FIELD = BLOCK_REFERENCE_KIND_FIELD + sizeof(uint16);
/// Block reference field: uint32 stored block number of a Mixed block; zero otherwise.
inline constexpr usize BLOCK_REFERENCE_BLOCK_FIELD = BLOCK_REFERENCE_MATERIAL_FIELD + sizeof(uint16);
/// Size of one block reference.
inline constexpr usize BLOCK_REFERENCE_BYTES = BLOCK_REFERENCE_BLOCK_FIELD + sizeof(uint32);

/// Size of one stored block: BLOCK_CELLS uint16 palette indices.
inline constexpr usize BLOCK_RECORD_BYTES = usize{BLOCK_CELLS} * sizeof(uint16);

/// Largest admitted cooked asset in bytes.
inline constexpr usize MAX_ASSET_BYTES =
    HEADER_BYTES + usize{MAX_PALETTE_ENTRIES} * PALETTE_RECORD_BYTES + usize{MAX_CHUNKS} * CHUNK_RECORD_BYTES +
    usize{MAX_CHUNKS} * BLOCK_CELLS * BLOCK_REFERENCE_BYTES + usize{MAX_BLOCKS} * BLOCK_RECORD_BYTES;

/// Byte count every supported target can address, including 32-bit WebAssembly.
inline constexpr usize MAX_ADDRESSABLE_BYTES = usize{1} << 31;

/// @brief Number of chunks or blocks that cover `cells` cells along one axis.
/// @param cells Cells along the axis.
/// @param edgeCells Cells along one edge of a chunk or block; nonzero.
[[nodiscard]] constexpr uint32 GetCoveringCount(uint32 cells, uint32 edgeCells) noexcept
{
    return cells / edgeCells + (cells % edgeCells != 0 ? 1U : 0U);
}

// tests/voxel_format_tests.cpp pins the version 1 field offsets and record widths.
static_assert(MAX_ASSET_BYTES < MAX_ADDRESSABLE_BYTES, "cooked assets must be addressable on 32-bit targets");
} // namespace ludus::content::voxel_format
