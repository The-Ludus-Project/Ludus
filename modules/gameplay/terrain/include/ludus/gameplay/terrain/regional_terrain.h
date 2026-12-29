#pragma once

/// @file
/// @brief Runtime collision and canonical physical queries across a fine regional DTM, its welded transition strip
/// and the surrounding coarse revision (Ludus::GameplayTerrain).
///
/// Matches the joined surface layout produced by tools/terrain-import/region.py: the fine revision occupies the
/// centred square, a four-sided triangle strip welds the untouched fine perimeter to the coarse ring
/// [OuterFirst, OuterLast], and the coarse revision covers the exterior. Coarse triangles inside the ring are never
/// queried. Queries are allocation-free and `noexcept`. See "Import a regional elevation survey" in
/// docs/modules/content/terrain.md.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/triangle_mesh.h>

namespace ludus::gameplay::terrain
{
/// Outcome of initializing or querying a regional terrain collision surface. Failures preserve caller outputs.
enum class RegionalTerrainStatus : foundation::uint8
{
    Success,          ///< The operation completed and wrote its output.
    InvalidArgument,  ///< A layout, ring, coordinate or query parameter violates the contract.
    Malformed,        ///< A manifest, page range or page digest failed content validation.
    OutsideDomain,    ///< The queried horizontal point lies outside the coarse surrounding footprint.
    Miss,             ///< The finite ray segment did not intersect the regional surface.
    BudgetExceeded,   ///< Ray traversal exhausted the caller-supplied cell budget.
    AllocationFailed, ///< CPU storage could not be allocated during initialization or strip export.
    CollisionFailed,  ///< PhysicsCollision rejected the transition strip geometry.
};

/// Surface tier that answered a sample or raycast query.
enum class RegionalTerrainZone : foundation::uint8
{
    Fine,            ///< Native fine DTM revision inside the centred fine footprint.
    TransitionStrip, ///< Welded four-sided strip bridging the fine perimeter to the coarse ring.
    Coarse,          ///< Surrounding coarse revision outside the transition ring.
};

/// Coarse ring indices bounding the transition strip, matching terrain.source.json's transition record.
struct RegionalTerrainRing final
{
    /// Smallest coarse sample column and row of the outer ring; strictly greater than zero.
    foundation::uint32 OuterFirst = 0;
    /// Largest coarse sample column and row of the outer ring; strictly less than CoarseSamplesPerSide - 1.
    foundation::uint32 OuterLast = 0;
};

/// Borrowed inputs describing one cooked regional terrain pair from tools/terrain-import.
struct RegionalTerrainSource final
{
    foundation::BorrowedView<const foundation::uint8> FineManifestBytes;   ///< Fine revision manifest bytes.
    foundation::BorrowedView<const foundation::uint8> FinePagePackBytes;   ///< Fine revision page pack bytes.
    foundation::BorrowedView<const foundation::uint8> CoarseManifestBytes; ///< Coarse revision manifest bytes.
    foundation::BorrowedView<const foundation::uint8> CoarsePagePackBytes; ///< Coarse revision page pack bytes.
    RegionalTerrainRing Ring{};                                            ///< Centred outer coarse ring indices.
};

/// Summary counts, sizes and metric extents of an initialized regional terrain surface.
struct RegionalTerrainMetrics final
{
    foundation::uint32 FineSamplesPerSide = 0;          ///< Odd sample count per side of the fine revision.
    foundation::uint32 CoarseSamplesPerSide = 0;        ///< Odd sample count per side of the coarse revision.
    foundation::float32 FineSpacingMetres = 0;          ///< Horizontal sample spacing of the fine revision in metres.
    foundation::float32 CoarseSpacingMetres = 0;        ///< Horizontal sample spacing of the coarse revision in metres.
    foundation::usize FinePageCount = 0;                ///< Total pages in the fine revision.
    foundation::usize CoarsePageCount = 0;              ///< Total pages in the coarse revision.
    foundation::uint64 FineCookedBytes = 0;             ///< Manifest plus page-pack bytes of the fine revision.
    foundation::uint64 CoarseCookedBytes = 0;           ///< Manifest plus page-pack bytes of the coarse revision.
    foundation::usize StripTriangleCount = 0;           ///< Triangles in the welded transition strip.
    foundation::float64 FineHalfExtentMetres = 0;       ///< Half width of the centred fine footprint in metres.
    foundation::float64 TransitionHalfExtentMetres = 0; ///< Half width of the outer coarse ring in metres.
    foundation::float64 CoarseHalfExtentMetres = 0;     ///< Half width of the full coarse footprint in metres.
};

/// Exact surface contact returned by a vertical physical sample query.
struct RegionalTerrainSample final
{
    foundation::float64 HeightMetres = 0;                 ///< Elevation in local metres.
    foundation::math::Vector3d NormalWorld{};             ///< Upward unit contact normal.
    RegionalTerrainZone Zone = RegionalTerrainZone::Fine; ///< Tier owning the sampled point.
};

/// Nearest ray intersection against the fine revision, transition strip and exterior coarse revision.
struct RegionalTerrainHit final
{
    foundation::float64 DistanceMetres = 0;               ///< Distance along the normalized ray direction in metres.
    foundation::math::Vector3d PositionWorld{};           ///< World-space hit position in local metres.
    foundation::math::Vector3d NormalWorld{};             ///< Upward unit contact normal.
    RegionalTerrainZone Zone = RegionalTerrainZone::Fine; ///< Tier owning the hit triangle.
};

/// Build the welded four-sided transition strip vertices and indices matching tools/terrain-import/region.py.
///
/// Reads heights strictly from the decoded fine and coarse page cores. The returned vertices hold only the
/// deduplicated inner fine ring followed by the deduplicated outer coarse ring, in clockwise XZ order
/// (north, east, south, west).
/// @param fineManifest Validated fine revision manifest (odd square domain).
/// @param finePages Decoded fine pages in canonical row-major order.
/// @param coarseManifest Validated coarse revision manifest (odd square domain).
/// @param coarsePages Decoded coarse pages in canonical row-major order.
/// @param ring Outer coarse ring indices strictly enclosing the fine footprint.
/// @param outPositionsWorld Replaced only on Success with local-space vertices in metres.
/// @param outIndices Replaced only on Success with upward-wound triangle corner indices.
[[nodiscard]] RegionalTerrainStatus
TryBuildRegionalTransitionStrip(const content::terrain::TerrainManifest& fineManifest,
                                foundation::BorrowedView<const content::terrain::TerrainPage> finePages,
                                const content::terrain::TerrainManifest& coarseManifest,
                                foundation::BorrowedView<const content::terrain::TerrainPage> coarsePages,
                                RegionalTerrainRing ring,
                                foundation::Array<foundation::math::Vector3>& outPositionsWorld,
                                foundation::Array<foundation::uint32>& outIndices) noexcept;

/// Immutable, move-only owner of a regional DTM pair and its cooked transition-strip collision mesh.
///
/// After initialization, queries perform no heap allocation, no loading and never fall back to coarse heights
/// beneath the fine patch or transition strip.
class RegionalTerrainCollision final
{
public:
    /// Construct an empty, uninitialized regional surface without allocating.
    RegionalTerrainCollision() noexcept = default;
    /// Move-only owner; transfer keeps the cooked geometry valid.
    RegionalTerrainCollision(RegionalTerrainCollision&& other) noexcept = default;
    /// Move-assign, replacing any previously initialized surface.
    RegionalTerrainCollision& operator=(RegionalTerrainCollision&& other) noexcept = default;

    /// Validate both cooked revisions, decode all pages and cook the welded transition strip mesh.
    /// Failure leaves any previously initialized state intact.
    /// @param source Borrowed manifest bytes, page-pack bytes and outer ring indices.
    [[nodiscard]] RegionalTerrainStatus TryInitialize(const RegionalTerrainSource& source) noexcept;

    /// Whether both revisions and the transition-strip collision mesh are ready for queries.
    [[nodiscard]] LUDUS_INLINE bool IsInitialized() const noexcept
    {
        return mStripMesh.IsCooked();
    }

    /// Summary metrics of the initialized regional surface; zeroed before initialization.
    [[nodiscard]] LUDUS_INLINE const RegionalTerrainMetrics& GetMetrics() const noexcept
    {
        return mMetrics;
    }

    /// Outer coarse ring indices used by the welded transition strip.
    [[nodiscard]] LUDUS_INLINE RegionalTerrainRing GetRing() const noexcept
    {
        return mRing;
    }

    /// Cooked static triangle mesh of the four-sided transition strip, for direct box/convex casts or inspection.
    [[nodiscard]] LUDUS_INLINE const physics::collision::TriangleMesh& GetTransitionStripMesh() const noexcept
    {
        return mStripMesh;
    }

    /// Sample the canonical physical height and upward contact normal at a local horizontal position in metres.
    /// Inside the fine footprint, samples the fine revision at its declared native resolution regardless of visual
    /// LOD. Inside the transition ring, queries the welded strip mesh. Outside the ring, samples the coarse revision.
    /// @param xMetres Local X coordinate in metres (+X is east from the fine centre).
    /// @param zMetres Local Z coordinate in metres (+Z is south from the fine centre).
    /// @param outSample Written only on Success.
    [[nodiscard]] RegionalTerrainStatus TrySampleHeight(foundation::float64 xMetres,
                                                        foundation::float64 zMetres,
                                                        RegionalTerrainSample& outSample) const noexcept;

    /// Intersect a finite ray segment against the fine revision, transition strip and exterior coarse revision.
    /// Coarse cells inside [OuterFirst, OuterLast) are excluded so rays crossing the hole never strike hidden coarse
    /// geometry.
    /// @param originWorld Finite ray origin in local metres.
    /// @param directionWorld Finite nonzero ray direction; normalized before traversal.
    /// @param maxDistanceMetres Nonnegative finite segment length in metres.
    /// @param cellBudget Maximum grid cells inspected across tile scans before returning BudgetExceeded.
    /// @param outHit Nearest contact, written only on Success.
    [[nodiscard]] RegionalTerrainStatus TryRaycast(const foundation::math::Vector3d& originWorld,
                                                   const foundation::math::Vector3d& directionWorld,
                                                   foundation::float64 maxDistanceMetres,
                                                   foundation::usize cellBudget,
                                                   RegionalTerrainHit& outHit) const noexcept;

private:
    content::terrain::TerrainManifest mFineManifest;
    content::terrain::TerrainManifest mCoarseManifest;
    foundation::Array<content::terrain::TerrainPage> mFinePages;
    foundation::Array<content::terrain::TerrainPage> mCoarsePages;
    physics::collision::TriangleMesh mStripMesh;
    RegionalTerrainRing mRing{};
    RegionalTerrainMetrics mMetrics{};
    foundation::float64 mStripMinHeightMetres = 0;
    foundation::float64 mStripMaxHeightMetres = 0;

    [[nodiscard]] RegionalTerrainStatus sampleFineHeight(foundation::float64 xMetres,
                                                         foundation::float64 zMetres,
                                                         RegionalTerrainSample& outSample) const noexcept;
    [[nodiscard]] RegionalTerrainStatus sampleCoarseHeight(foundation::float64 xMetres,
                                                           foundation::float64 zMetres,
                                                           RegionalTerrainSample& outSample) const noexcept;
    [[nodiscard]] RegionalTerrainStatus sampleStripHeight(foundation::float64 xMetres,
                                                          foundation::float64 zMetres,
                                                          RegionalTerrainSample& outSample) const noexcept;
};
} // namespace ludus::gameplay::terrain
