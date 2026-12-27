#pragma once

/// @file
/// All-resident terrain detail selection. The view changes index ranges over T2 vertex buffers.
/// See docs/modules/graphics/terrain.md for the error model and budget policy.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>

namespace ludus::graphics::terrain
{
/// Bits set on the finer side of a 2:1 seam, in patch coordinates.
inline constexpr foundation::uint32 TERRAIN_STITCH_NORTH = 1;
/// Stitch the maximum Z edge.
inline constexpr foundation::uint32 TERRAIN_STITCH_SOUTH = 2;
/// Stitch the minimum X edge.
inline constexpr foundation::uint32 TERRAIN_STITCH_WEST = 4;
/// Stitch the maximum X edge.
inline constexpr foundation::uint32 TERRAIN_STITCH_EAST = 8;
/// All subsets of the four edge bits.
inline constexpr foundation::uint32 TERRAIN_STITCH_PATTERNS = 2 * TERRAIN_STITCH_EAST;
/// Strides 1 through 128 in powers of two.
inline constexpr foundation::uint32 TERRAIN_LOD_LEVELS = 8;
static_assert((1U << (TERRAIN_LOD_LEVELS - 1)) == MAX_TERRAIN_RENDER_PATCH_CELLS);

/// One patch measured in the anchor frame of the resident vertex buffers.
struct TerrainLodPatch final
{
    /// Axis-aligned bounds of the finest vertices, in metres.
    foundation::math::Aabb3 BoundsAnchor{};
    /// Conservative vertical error in metres for each log2 stride, including all legal stitches.
    foundation::StaticArray<foundation::float64, TERRAIN_LOD_LEVELS> ErrorsMetres{};
    /// Finest unstitched error, including quantization and rounding.
    foundation::float64 FinestErrorMetres = 0;
    /// Finest cells per axis used to measure this patch.
    foundation::uint32 Cells = 0;
};

/// Measure one square, regular T2 patch against its canonical triangulation. Pass the owning page's
/// maximum height quantization error in metres. Vertices are borrowed only for this call. Accepts
/// even patch edges up to MAX_TERRAIN_RENDER_PATCH_CELLS. Failure leaves outPatch unchanged.
[[nodiscard]] TerrainRenderStatus TryMeasureTerrainLodPatch(foundation::uint32 cells,
                                                            foundation::BorrowedView<const TerrainVertex> vertices,
                                                            foundation::float32 quantizationMetres,
                                                            TerrainLodPatch& outPatch) noexcept;

/// Finest triangle diagonal in a regular XZ grid.
enum class TerrainGridDiagonal : foundation::uint8
{
    /// Cooked pages connect the minimum corner to the maximum corner.
    MinimumToMaximum,
    /// World preview meshes connect the +X corner to the +Z corner.
    EastToSouth,
};

/// Build a single indexed cut for a solid square tile with unknown external neighbours.
/// Retain every perimeter sample and step inward through balanced 2:1 rings. Supply
/// (cells + 1)^2 row-major mesh positions on a regular XZ lattice in metres, with cells
/// divisible by four. Stride is 2 or 4. The caller owns the borrowed input for this call.
/// On success append zero-based vertex indices up to the total index limit and return the
/// maximum vertical deviation from the supplied finest triangles, before object scaling.
/// Return Success or report invalid lattice, storage, coordinates, capacity or allocation.
/// Failure preserves the index sequence and error. Use exclusive output storage. No device is needed.
[[nodiscard]] TerrainRenderStatus
TryAppendTerrainGridCut(foundation::BorrowedView<const foundation::math::Vector3> positions,
                        foundation::uint32 cells,
                        TerrainGridDiagonal diagonal,
                        foundation::uint32 stride,
                        foundation::usize indexLimit,
                        foundation::Array<foundation::uint32>& inoutIndices,
                        foundation::float64& outErrorMetres) noexcept;

/// Per-view selection settings for a canonical 0..w clip volume.
struct TerrainLodView final
{
    /// Physical viewport height in pixels, required for detail selection.
    foundation::uint32 HeightPixels = 0;
    /// Refine when the vertical error estimate exceeds this many pixels.
    foundation::float64 RefinePixels = 2;
    /// Previously refined patches merge only below this positive threshold.
    foundation::float64 MergePixels = 1;
    /// Hard maximum vertical deviation from the finest surface including quantization, in metres.
    foundation::float64 MaximumErrorMetres = MAX_TERRAIN_ANCHOR_OFFSET_METRES;
    /// Maximum number of stride halvings across visible patches, including required neighbours.
    foundation::usize MaximumRefinements = ~foundation::usize{0};
    /// Choose the matching far-plane convention for the supplied projection.
    foundation::math::FrustumMode Mode = foundation::math::FrustumMode::FinitePerspectiveOrOrthographic;
};

/// A selected patch's range in the hierarchy's shared 16-bit index buffer.
struct TerrainLodDraw final
{
    /// Row-major patch index across the revision.
    foundation::usize Patch = 0;
    /// First index in elements.
    foundation::usize FirstIndex = 0;
    /// Number of triangle-list indices.
    foundation::uint32 IndexCount = 0;
    /// Spacing in finest cells between retained interior vertices.
    foundation::uint32 Stride = 1;
    /// Union of TERRAIN_STITCH_* edges.
    foundation::uint32 StitchMask = 0;
};

/// Costs and achieved bounds of one legal cut.
struct TerrainLodStatistics final
{
    /// Hierarchy nodes tested, including rejected subtrees.
    foundation::usize VisitedNodes = 0;
    /// Edge-neighbour lookups during balancing and stitching.
    foundation::usize NeighbourChecks = 0;
    /// Selected stride halvings, including mandatory refinements.
    foundation::usize Refinements = 0;
    /// Drawn triangles after stitching and removing holes.
    foundation::usize Triangles = 0;
    /// Maximum selected vertical error bound, in metres.
    foundation::float64 ErrorMetres = 0;
    /// Maximum projected estimate in pixels, not a screen-space guarantee.
    foundation::float64 ErrorPixels = 0;
    /// A complete refinement wave exceeded the budget and was rejected.
    bool IsBudgetLimited = false;
};

/// Owned all-resident patch hierarchy and one view's hysteresis state. Use a separate instance per
/// independent view. Methods are synchronous and require exclusive access during updates.
class TerrainLodHierarchy final
{
public:
    /// Copy measured patches in revision row-major order and cache index patterns. Pass either an empty
    /// hole view or patch-major, row-major bytes per finest cell (1 removes both triangles, 0 is solid).
    /// All patches must have the same dimensions. Invalid input or allocation failure preserves this object.
    [[nodiscard]] TerrainRenderStatus TryBuild(foundation::uint32 patchesX,
                                               foundation::BorrowedView<const TerrainLodPatch> patches,
                                               foundation::BorrowedView<const foundation::uint8> holes = {}) noexcept;

    /// Cull and select using the same anchor-to-clip matrix as the GPU. No allocations. Invalid projection
    /// or settings return InvalidArgument. An impossible physical limit or mandatory refinement cost returns
    /// CapacityExceeded. Failure preserves the previous draws, statistics and hysteresis.
    [[nodiscard]] TerrainRenderStatus TrySelect(const foundation::math::Matrix4& anchorToClip,
                                                const TerrainLodView& view) noexcept;

    /// All patterns, borrowed until a successful rebuild, move or destruction.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const foundation::uint16> GetIndices() const noexcept
    {
        return mIndices.AsView();
    }

    /// Selected nonempty draws, borrowed until the next successful select, rebuild, move or destruction.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const TerrainLodDraw> GetDraws() const noexcept
    {
        return mDraws.AsView();
    }

    /// Most recent successful selection, or zeros before selection.
    [[nodiscard]] LUDUS_INLINE const TerrainLodStatistics& GetStatistics() const noexcept
    {
        return mStatistics;
    }

private:
    /// Cached triangle-list subrange excluding upload padding.
    struct Range final
    {
        /// Offset in 16-bit elements.
        foundation::usize First = 0;
        /// Number of indices, zero for a completely open patch.
        foundation::uint32 Count = 0;
    };
    /// Permanent patch measurements and scratch state for transactional selection.
    struct Patch final
    {
        /// Bounds and per-stride errors of the loaded patch.
        TerrainLodPatch Surface;
        /// Finest-cell indices when the patch contains holes.
        Range Opening;
        /// An authored opening forbids decimation and edge collapse.
        bool HasHoles = false;
        /// Visible during the current selection attempt.
        bool IsVisible = false;
        /// Drawn in the previous successful selection.
        bool WasVisible = false;
        /// The hard error bound or an opening requires full-resolution neighbours.
        bool IsEdgePinRequired = false;
        /// The projected error target requests full-resolution neighbours.
        bool ShouldPinEdges = false;
        /// Published log2 stride, retained for hysteresis.
        foundation::uint32 Level = 0;
        /// Candidate log2 stride while balancing.
        foundation::uint32 Trial = 0;
        /// Coarsest level satisfying mandatory constraints.
        foundation::uint32 Required = 0;
        /// Requested level before balancing and budget checks.
        foundation::uint32 Desired = 0;
        /// Projected vertical scale at the patch's nearest clip depth.
        foundation::float64 PixelsPerMetre = 0;
    };
    /// One entry in the preorder visibility hierarchy.
    struct Node final
    {
        /// Union of the descendant bounds in the current anchor frame.
        foundation::math::Aabb3 BoundsAnchor{};
        /// Row-major patch index for leaves.
        foundation::usize PatchIndex = 0;
        /// First node past this subtree.
        foundation::usize End = 0;
    };

    [[nodiscard]] bool
    appendNode(foundation::uint32 x, foundation::uint32 z, foundation::uint32 width, foundation::uint32 depth) noexcept;
    [[nodiscard]] bool appendPattern(foundation::uint32 stride,
                                     foundation::uint32 mask,
                                     foundation::BorrowedView<const foundation::uint8> holes,
                                     Range& outRange) noexcept;
    [[nodiscard]] foundation::usize balance(foundation::uint32 floorLevel,
                                            TerrainLodStatistics& inoutStatistics) noexcept;
    [[nodiscard]] foundation::uint32 getMask(foundation::usize index,
                                             TerrainLodStatistics& inoutStatistics) const noexcept;

    foundation::uint32 mWidth = 0;
    foundation::uint32 mCells = 0;
    foundation::uint32 mLastLevel = 0;
    foundation::Array<Node> mNodes;
    foundation::Array<Patch> mPatches;
    foundation::Array<foundation::usize> mVisible;
    foundation::Array<foundation::uint16> mIndices;
    foundation::StaticArray<foundation::StaticArray<Range, TERRAIN_STITCH_PATTERNS>, TERRAIN_LOD_LEVELS> mPatterns{};
    foundation::Array<TerrainLodDraw> mDraws;
    TerrainLodStatistics mStatistics;
};
} // namespace ludus::graphics::terrain
