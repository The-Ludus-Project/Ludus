#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/voxel/voxel_grid.h>

/// @file
/// Deterministic LUVOX cook and validating decoder of Ludus::ContentVoxel.
///
/// The cook groups cells into chunks of 4³ blocks of 4³ cells, classifies each chunk and block
/// as empty, uniform or mixed, and stores each distinct mixed block once
/// (ludus/content/voxel_format/luvox.h). It uses integer arithmetic only and numbers blocks by
/// first reference, so equal grids cook to equal bytes on every host and every run.
///
/// Thanks to A. Ulschmid, M. Ott, J. Macho, M. Wimmer and S. Ohrhallinger, "NAADF: Globally
/// Illuminated Voxel Worlds Accelerated with Nested Axis-Aligned Distance Fields", Computer
/// Graphics Forum, 2026, e70413, https://doi.org/10.1111/cgf.70413, §§3.1–3.2, for the 4³
/// chunk/block/cell hierarchy and identical-block sharing. Ludus cooks on the CPU with a
/// first-reference block order instead of GPU hashing with atomics, and stores no distance
/// bounds in version 1. See docs/architecture/voxel-worlds.md, "Data model".
namespace ludus::content::voxel
{
/// @brief Counts of a cooked asset's chunk and block kinds, for tools and tests.
struct VoxelCookStatistics final
{
    uint32 ChunkCount = 0;                 ///< Chunks in the directory.
    uint32 EmptyChunkCount = 0;            ///< Chunks whose cells are all empty.
    uint32 UniformChunkCount = 0;          ///< Chunks filled with one index.
    uint32 MixedChunkCount = 0;            ///< Chunks with block references.
    uint32 EmptyBlockReferenceCount = 0;   ///< Empty blocks inside mixed chunks.
    uint32 UniformBlockReferenceCount = 0; ///< Uniform blocks inside mixed chunks.
    uint32 MixedBlockReferenceCount = 0;   ///< References to stored blocks.
    uint32 StoredBlockCount = 0;           ///< Distinct stored blocks; at most MixedBlockReferenceCount.
    usize ByteCount = 0;                   ///< Cooked asset size in bytes.
};

/// @brief Cook a valid grid into canonical LUVOX bytes.
/// @param grid Grid to cook; ValidateVoxelGrid must accept it.
/// @param outBytes Receives the cooked asset on success; unchanged on failure.
/// @param outStatisticsOrNull Receives the cooked counts on success when not null; unchanged on failure.
/// @return Success; the ValidateVoxelGrid failure; CapacityExceeded above MAX_BLOCKS stored blocks;
///         or AllocationFailed.
[[nodiscard]] VoxelResult TryCookVoxelGrid(const VoxelGrid& grid,
                                           foundation::Array<uint8>& outBytes,
                                           VoxelCookStatistics* outStatisticsOrNull = nullptr) noexcept;

/// @brief Validate cooked LUVOX bytes and decode them into a grid.
///
/// Checks the magic, version, header ranges and exact byte size, every record field, and every
/// canonical-form rule of luvox.h, including block numbering and sharing. Accepted bytes are
/// therefore exactly what TryCookVoxelGrid writes for the decoded grid.
/// @param bytes Cooked asset of at most voxel_format::MAX_ASSET_BYTES bytes.
/// @param outGrid Receives the decoded grid on success; unchanged on failure.
/// @param outStatisticsOrNull Receives the asset's counts on success when not null; unchanged on failure.
/// @return Success, or the first failure with its field and byte offset.
[[nodiscard]] VoxelResult TryDecodeVoxelAsset(foundation::BorrowedView<const uint8> bytes,
                                              VoxelGrid& outGrid,
                                              VoxelCookStatistics* outStatisticsOrNull = nullptr) noexcept;
} // namespace ludus::content::voxel
