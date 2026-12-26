#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

/// @file
/// Internal V3 measurement helpers: optional empty-space bounds packed in the 30 free bits of empty
/// 32-bit voxel node words, matching Ulschmid et al., NAADF §§3.1–3.3 (doi:10.1111/cgf.70413).
/// Bounds remain a derived cache: zero bound bits always mean "skip only this node".
namespace ludus::graphics::renderer::internal
{
/// Traversal and node-encoding mode compared in Voxel V3 (#3787).
enum class VoxelBoundMode : foundation::uint8
{
    Bare = 0,        ///< Existing V2 node encoding with no empty-space bounds.
    Chebyshev = 1,   ///< Tagged uint32 nodes: empty nodes carry an 8-bit Chebyshev radius.
    Directional = 2, ///< Tagged uint32 nodes: empty nodes carry six 5-bit axis-aligned bounds.
};

/// Two-bit node tag occupying bits [0, 2) of a tagged uint32 node word.
inline constexpr foundation::uint32 VOXEL_NODE_TAG_BITS = 2;
/// Mask for the two-bit node tag.
inline constexpr foundation::uint32 VOXEL_NODE_TAG_MASK = (foundation::uint32{1} << VOXEL_NODE_TAG_BITS) - 1;
/// Tag for an empty node; bits [2, 32) store the bound payload (zero means no bound).
inline constexpr foundation::uint32 VOXEL_NODE_TAG_EMPTY = 0;
/// Tag for a uniform filled node; bits [2, 18) store the 16-bit palette index.
inline constexpr foundation::uint32 VOXEL_NODE_TAG_UNIFORM = 1;
/// Tag for a mixed node; bits [2, 32) store the relative child offset in node words.
inline constexpr foundation::uint32 VOXEL_NODE_TAG_MIXED = 2;

/// Bits holding the Chebyshev empty-node radius inside an empty tagged node word.
inline constexpr foundation::uint32 VOXEL_CHEBYSHEV_BITS = 8;
/// Largest Chebyshev empty-node radius stored in an empty tagged node word.
inline constexpr foundation::uint32 VOXEL_CHEBYSHEV_MAX_BOUND = (foundation::uint32{1} << VOXEL_CHEBYSHEV_BITS) - 1;
/// Mask for the Chebyshev radius after shifting right by VOXEL_NODE_TAG_BITS.
inline constexpr foundation::uint32 VOXEL_CHEBYSHEV_MASK = VOXEL_CHEBYSHEV_MAX_BOUND;

/// Bits per face for each of the six directional bounds (-X, +X, -Y, +Y, -Z, +Z).
inline constexpr foundation::uint32 VOXEL_DIRECTIONAL_BITS = 5;
/// Largest directional empty-node distance per face (6 * 5 = 30 bits in bits [2, 32)).
inline constexpr foundation::uint32 VOXEL_DIRECTIONAL_MAX_BOUND = (foundation::uint32{1} << VOXEL_DIRECTIONAL_BITS) - 1;
/// Mask for one five-bit directional bound.
inline constexpr foundation::uint32 VOXEL_DIRECTIONAL_MASK = VOXEL_DIRECTIONAL_MAX_BOUND;
/// Number of faces encoded by directional bounds (-X, +X, -Y, +Y, -Z, +Z).
inline constexpr foundation::usize VOXEL_BOUND_FACE_COUNT = 2 * VOXEL_AXES;

/// Repacked node words for one VoxelAsset under a selected VoxelBoundMode.
struct VoxelBoundHierarchy final
{
    VoxelBoundMode Mode = VoxelBoundMode::Bare;  ///< Encoding stored in Nodes.
    VoxelCoordinates Size{};                     ///< Grid dimensions in cells.
    foundation::float64 CellSize = 0;            ///< Cell edge length in object metres.
    foundation::uint32 FirstBlock = 0;           ///< First mixed-chunk block-reference node index.
    foundation::uint32 FirstCell = 0;            ///< First stored-block cell node index.
    foundation::Array<foundation::uint32> Nodes; ///< Packed node words (same word count as VoxelAsset::GetNodes).
};

/// Statistics collected while constructing a VoxelBoundHierarchy.
struct VoxelBoundBuildStats final
{
    foundation::uint64 BuildNanoseconds = 0;   ///< Elapsed CPU time for bound computation only.
    foundation::usize NodeCount = 0;           ///< Total uint32 node words in the hierarchy.
    foundation::usize EmptyChunkCount = 0;     ///< Empty chunk-level nodes.
    foundation::usize EmptyBlockCount = 0;     ///< Empty block-reference nodes inside mixed chunks.
    foundation::usize EmptyCellCount = 0;      ///< Empty cell-level nodes inside stored mixed blocks.
    foundation::usize NonZeroBoundCount = 0;   ///< Empty nodes that received at least one nonzero bound.
    foundation::usize InlineNodeBytes = 0;     ///< Resident GPU bytes when packed inline (NodeCount * 4).
    foundation::usize SideTableBoundBytes = 0; ///< Extra bytes if stored as a separate bound array.
};

/// Per-ray traversal counters for comparing Bare, Chebyshev and Directional stepping.
struct VoxelTraversalStats final
{
    foundation::uint32 Steps = 0;    ///< Outer empty/excluded skip iterations executed.
    foundation::uint32 Descents = 0; ///< Total hierarchy node words inspected across descents.
};

/// Pack a tagged uniform node word.
[[nodiscard]] LUDUS_INLINE foundation::uint32 PackUniformVoxelNode(foundation::uint32 material) noexcept
{
    return (material << VOXEL_NODE_TAG_BITS) | VOXEL_NODE_TAG_UNIFORM;
}

/// Pack a tagged mixed node word.
[[nodiscard]] LUDUS_INLINE foundation::uint32 PackMixedVoxelNode(foundation::uint32 childOffset) noexcept
{
    return (childOffset << VOXEL_NODE_TAG_BITS) | VOXEL_NODE_TAG_MIXED;
}

/// Pack a tagged empty node with a Chebyshev radius.
[[nodiscard]] LUDUS_INLINE foundation::uint32 PackChebyshevVoxelNode(foundation::uint32 radius) noexcept
{
    return ((radius & VOXEL_CHEBYSHEV_MASK) << VOXEL_NODE_TAG_BITS) | VOXEL_NODE_TAG_EMPTY;
}

/// Pack a tagged empty node with six 5-bit directional bounds (-X, +X, -Y, +Y, -Z, +Z).
[[nodiscard]] LUDUS_INLINE foundation::uint32
PackDirectionalVoxelNode(foundation::StaticArray<foundation::uint32, VOXEL_BOUND_FACE_COUNT> bounds) noexcept
{
    foundation::uint32 payload = 0;
    for (foundation::usize face = 0; face < VOXEL_BOUND_FACE_COUNT; ++face)
    {
        payload |= (bounds[face] & VOXEL_DIRECTIONAL_MASK) << (face * VOXEL_DIRECTIONAL_BITS);
    }
    return (payload << VOXEL_NODE_TAG_BITS) | VOXEL_NODE_TAG_EMPTY;
}

/// Build a VoxelBoundHierarchy from raw untagged LUVOX hierarchy node words. Preserves outHierarchy on failure.
[[nodiscard]] bool
TryBuildVoxelBoundHierarchyFromRawNodes(foundation::BorrowedView<const foundation::uint32> sourceNodes,
                                        VoxelCoordinates size,
                                        foundation::float64 cellSize,
                                        VoxelBoundMode mode,
                                        VoxelBoundHierarchy& outHierarchy,
                                        VoxelBoundBuildStats* outStatsOrNull = nullptr) noexcept;

/// Build a VoxelBoundHierarchy from a loaded VoxelAsset (accepts either legacy untagged or tagged words).
/// Preserves outHierarchy on failure.
[[nodiscard]] bool TryBuildVoxelBoundHierarchy(const VoxelAsset& asset,
                                               VoxelBoundMode mode,
                                               VoxelBoundHierarchy& outHierarchy,
                                               VoxelBoundBuildStats* outStatsOrNull = nullptr) noexcept;

/// Clear all bound payloads on empty nodes, leaving hierarchy topology and occupied cells intact.
void ResetVoxelBounds(VoxelBoundHierarchy& inoutHierarchy) noexcept;

/// Range and stride selection for simulating partially rebuilt bound caches.
struct VoxelBoundResetRange final
{
    foundation::usize FirstNode = 0;        ///< First node index to consider.
    foundation::usize NodeCount = 0;        ///< Number of consecutive nodes to inspect.
    foundation::usize Stride = 1;           ///< Repeating modulus across node indices (must be nonzero).
    foundation::usize ClearedPerStride = 1; ///< Leading entries within each stride cleared to zero.
};

/// Clear bound payloads on empty nodes matching `range`, to simulate partially rebuilt caches.
void ResetVoxelBoundSubset(VoxelBoundHierarchy& inoutHierarchy, VoxelBoundResetRange range) noexcept;

/// Trace a single placed voxel instance using a VoxelBoundHierarchy, matching TryTraceVoxels
/// and the V1 CPU oracle on cell, face, material and distance.
[[nodiscard]] bool TryTraceVoxelBounds(const VoxelInstance& instance,
                                       const VoxelBoundHierarchy& hierarchy,
                                       foundation::uint32 instanceIndex,
                                       const VoxelQueryRay& ray,
                                       VoxelInteraction& outHit,
                                       VoxelTraversalStats* outStatsOrNull = nullptr) noexcept;
} // namespace ludus::graphics::renderer::internal
