#include <ludus/gameplay/terrain/regional_terrain.h>

#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/status.h>

namespace ludus::gameplay::terrain
{
namespace
{
using namespace foundation;
namespace math = foundation::math;
namespace surface = content::terrain;
namespace collision = physics::collision;

constexpr uint32 RING_SIDE_COUNT = 4;
constexpr uint32 CORNERS_PER_TRIANGLE = 3;
constexpr uint32 MIN_ODD_DOMAIN_SAMPLES = 3;
constexpr usize MAX_INDEX_VALUE = 0xFFFFFFFFULL;
constexpr float64 STRIP_RAY_MARGIN_METRES = 1.0;
constexpr float64 STRIP_CLIP_MARGIN_METRES = 1.0e-3;
constexpr float64 STRIP_CONTACT_TOLERANCE_METRES = 1.0e-5;
constexpr float64 TRIANGLE_INTERSECTION_EPSILON = 1.0e-12;
constexpr float64 DIRECTION_EPSILON_SQUARED = 1.0e-30;

struct GridSample final
{
    uint32 Column = 0;
    uint32 Row = 0;
};

struct CenteredAxis final
{
    uint32 SamplesPerSide = 0;
    float32 SpacingMetres = 0;
};

struct RingCursor final
{
    uint32 Turn = 0;
    uint32 Step = 0;
};

struct HorizontalPoint final
{
    float64 XMetres = 0;
    float64 ZMetres = 0;
};

struct HorizontalBox final
{
    float64 MinX = 0;
    float64 MaxX = 0;
    float64 MinZ = 0;
    float64 MaxZ = 0;
};

struct RaySegment final
{
    math::Vector3d OriginWorld{};
    math::Vector3d DirectionWorld{};
    float64 MaxDistanceMetres = 0;
};

struct TriangleVertices final
{
    math::Vector3d First{};
    math::Vector3d Second{};
    math::Vector3d Third{};
};

struct TierView final
{
    const surface::TerrainManifest* ManifestOrNull = nullptr;
    BorrowedView<const surface::TerrainPage> Pages;
    uint32 SamplesPerSide = 0;
};

struct CoarsePageQuery final
{
    const surface::TerrainPage* PageOrNull = nullptr;
    GridSample Origin{};
    uint32 CellsPerPage = 0;
    CenteredAxis Axis{};
    RegionalTerrainRing Ring{};
};

struct RaycastState final
{
    usize RemainingBudget = 0;
    bool HasHit = false;
    RegionalTerrainHit BestHit{};
};

struct DomainBounds final
{
    uint32 FineSamples = 0;
    uint32 CoarseSamples = 0;
    float64 FineHalfExtentMetres = 0;
    float64 TransitionHalfExtentMetres = 0;
    float64 CoarseHalfExtentMetres = 0;
};

[[nodiscard]] bool IsFiniteVector(const math::Vector3d& vector) noexcept
{
    return math::IsFinite(vector.X) == true && math::IsFinite(vector.Y) == true && math::IsFinite(vector.Z) == true;
}

struct ClippedInterval final
{
    float64 EnterMetres = 0;
    float64 ExitMetres = 0;
};

struct AxisClipBounds final
{
    float64 Origin = 0;
    float64 Direction = 0;
    float64 MinBound = 0;
    float64 MaxBound = 0;
};

[[nodiscard]] bool TryClipAxis(const AxisClipBounds& axis, ClippedInterval& inoutInterval) noexcept
{
    if (axis.Direction == 0.0)
    {
        return axis.Origin >= axis.MinBound && axis.Origin <= axis.MaxBound;
    }
    const float64 first = (axis.MinBound - axis.Origin) / axis.Direction;
    const float64 second = (axis.MaxBound - axis.Origin) / axis.Direction;
    inoutInterval.EnterMetres = math::Max(inoutInterval.EnterMetres, math::Min(first, second));
    inoutInterval.ExitMetres = math::Min(inoutInterval.ExitMetres, math::Max(first, second));
    return inoutInterval.EnterMetres <= inoutInterval.ExitMetres;
}

[[nodiscard]] bool TryClipRayToAabb(const RaySegment& ray,
                                    const math::Aabb3& bounds,
                                    float64 marginMetres,
                                    ClippedInterval& outInterval) noexcept
{
    ClippedInterval interval{0.0, ray.MaxDistanceMetres};
    const AxisClipBounds axisX{ray.OriginWorld.X,
                               ray.DirectionWorld.X,
                               static_cast<float64>(bounds.Min.X) - marginMetres,
                               static_cast<float64>(bounds.Max.X) + marginMetres};
    const AxisClipBounds axisY{ray.OriginWorld.Y,
                               ray.DirectionWorld.Y,
                               static_cast<float64>(bounds.Min.Y) - marginMetres,
                               static_cast<float64>(bounds.Max.Y) + marginMetres};
    const AxisClipBounds axisZ{ray.OriginWorld.Z,
                               ray.DirectionWorld.Z,
                               static_cast<float64>(bounds.Min.Z) - marginMetres,
                               static_cast<float64>(bounds.Max.Z) + marginMetres};
    if (TryClipAxis(axisX, interval) == false || TryClipAxis(axisY, interval) == false ||
        TryClipAxis(axisZ, interval) == false)
    {
        return false;
    }
    outInterval = interval;
    return true;
}

struct TileRayAxis final
{
    float64 OriginMetres = 0;
    float64 Direction = 0;
};

/// Match GetRayCellRange in ContentTerrain's terrain_surface.cpp so the shared budget reflects actual tile scans.
[[nodiscard]] uint32 ComputeTileRayAxisCells(TileRayAxis axis,
                                             const surface::TerrainTileDescription& description) noexcept
{
    const uint32 cellsPerSide = description.CellsPerSide;
    if (axis.Direction != 0.0)
    {
        return cellsPerSide;
    }
    const float64 spacingMetres = static_cast<float64>(description.SpacingMetres);
    if (axis.OriginMetres < 0.0 || axis.OriginMetres > static_cast<float64>(cellsPerSide) * spacingMetres)
    {
        return 0;
    }
    uint32 column = static_cast<uint32>(axis.OriginMetres / spacingMetres);
    if (axis.OriginMetres < static_cast<float64>(column) * spacingMetres)
    {
        --column;
    }
    if (column > 0 && axis.OriginMetres == static_cast<float64>(column) * spacingMetres)
    {
        return math::Min(column + 1, cellsPerSide) - (column - 1);
    }
    return math::Min(column + 1, cellsPerSide) - column;
}

[[nodiscard]] usize ComputeTileRayCellCount(const surface::TerrainTile& tile,
                                            const surface::TerrainTileRay& ray) noexcept
{
    const surface::TerrainTileDescription description = tile.GetDescription();
    const uint32 columns = ComputeTileRayAxisCells({ray.OriginTile.X, ray.DirectionTerrain.X}, description);
    const uint32 rows = ComputeTileRayAxisCells({ray.OriginTile.Z, ray.DirectionTerrain.Z}, description);
    return static_cast<usize>(columns) * static_cast<usize>(rows);
}

[[nodiscard]] bool IsWithinCollisionRange(const math::Vector3& point) noexcept
{
    const float64 limit = static_cast<float64>(collision::MAX_COORDINATE_METERS);
    return math::IsFinite(point.X) == true && math::IsFinite(point.Y) == true && math::IsFinite(point.Z) == true &&
           math::Abs(static_cast<float64>(point.X)) <= limit && math::Abs(static_cast<float64>(point.Y)) <= limit &&
           math::Abs(static_cast<float64>(point.Z)) <= limit;
}

[[nodiscard]] uint32 GetDomainSamples(const surface::TerrainRevisionLayout& layout) noexcept
{
    return (layout.PagesX * layout.CellsPerPage) + 1;
}

[[nodiscard]] float64 ComputeCenteredCoordinate(uint32 sample, const CenteredAxis& axis) noexcept
{
    const int64 centered = static_cast<int64>(sample) - static_cast<int64>(axis.SamplesPerSide / 2);
    return static_cast<float64>(centered) * static_cast<float64>(axis.SpacingMetres);
}

/// Match tools/terrain-import/region.py::bridge(): walk north, east, south and west clockwise in XZ.
[[nodiscard]] GridSample GetRingSample(uint32 side, const RingCursor& cursor) noexcept
{
    const uint32 last = side - 1;
    switch (cursor.Turn)
    {
        case 0:
            return {cursor.Step, 0};
        case 1:
            return {last, cursor.Step};
        case 2:
            return {last - cursor.Step, last};
        default:
            return {0, last - cursor.Step};
    }
}

[[nodiscard]] uint32 GetRingVertexIndex(uint32 edgesPerSide, const RingCursor& cursor) noexcept
{
    const uint32 vertexCount = RING_SIDE_COUNT * edgesPerSide;
    return ((cursor.Turn * edgesPerSide) + cursor.Step) % vertexCount;
}

[[nodiscard]] RegionalTerrainStatus ValidateManifestLayout(const surface::TerrainManifest& manifest,
                                                           uint32& outSamplesPerSide) noexcept
{
    if (manifest.IsEmpty() == true)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    const surface::TerrainRevisionLayout& layout = manifest.GetLayout();
    if (layout.PagesX == 0 || layout.PagesX != layout.PagesZ || layout.CellsPerPage == 0 ||
        math::IsFinite(layout.SpacingMetres) == false || layout.SpacingMetres <= 0 ||
        math::IsFinite(layout.Codec.OriginMetres) == false || math::IsFinite(layout.Codec.QuantumMetres) == false ||
        layout.Codec.QuantumMetres <= 0)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    const uint32 side = GetDomainSamples(layout);
    if (side < MIN_ODD_DOMAIN_SAMPLES || (side % 2) == 0)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    if (manifest.GetPageRecords().GetSize() != static_cast<usize>(layout.PagesX) * layout.PagesZ)
    {
        return RegionalTerrainStatus::Malformed;
    }
    outSamplesPerSide = side;
    return RegionalTerrainStatus::Success;
}

[[nodiscard]] RegionalTerrainStatus ValidatePair(const surface::TerrainManifest& fineManifest,
                                                 const surface::TerrainManifest& coarseManifest,
                                                 RegionalTerrainRing ring,
                                                 DomainBounds& outBounds) noexcept
{
    uint32 fineSamples = 0;
    uint32 coarseSamples = 0;
    const RegionalTerrainStatus fineStatus = ValidateManifestLayout(fineManifest, fineSamples);
    if (fineStatus != RegionalTerrainStatus::Success)
    {
        return fineStatus;
    }
    const RegionalTerrainStatus coarseStatus = ValidateManifestLayout(coarseManifest, coarseSamples);
    if (coarseStatus != RegionalTerrainStatus::Success)
    {
        return coarseStatus;
    }
    const surface::TerrainRevisionLayout& fineLayout = fineManifest.GetLayout();
    const surface::TerrainRevisionLayout& coarseLayout = coarseManifest.GetLayout();
    if (coarseLayout.SpacingMetres <= fineLayout.SpacingMetres ||
        fineLayout.Codec.OriginMetres != coarseLayout.Codec.OriginMetres)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    const uint32 fineHalfSamples = fineSamples / 2;
    const uint32 coarseCentre = coarseSamples / 2;
    if (ring.OuterFirst == 0 || ring.OuterLast >= coarseSamples - 1 || ring.OuterFirst >= ring.OuterLast ||
        ring.OuterFirst + ring.OuterLast != coarseSamples - 1 || ring.OuterFirst >= coarseCentre)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    const float64 fineHalf = static_cast<float64>(fineHalfSamples) * static_cast<float64>(fineLayout.SpacingMetres);
    const float64 transitionHalf =
        static_cast<float64>(ring.OuterLast - coarseCentre) * static_cast<float64>(coarseLayout.SpacingMetres);
    const float64 coarseHalf = static_cast<float64>(coarseCentre) * static_cast<float64>(coarseLayout.SpacingMetres);
    if (fineHalf <= 0 || transitionHalf <= fineHalf || coarseHalf <= transitionHalf)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    outBounds =
    {
        .FineSamples = fineSamples,
        .CoarseSamples = coarseSamples,
        .FineHalfExtentMetres = fineHalf,
        .TransitionHalfExtentMetres = transitionHalf,
        .CoarseHalfExtentMetres = coarseHalf,
    };
    return RegionalTerrainStatus::Success;
}

[[nodiscard]] RegionalTerrainStatus DecodeAllPages(const surface::TerrainManifest& manifest,
                                                   BorrowedView<const uint8> pagePackBytes,
                                                   Array<surface::TerrainPage>& outPages) noexcept
{
    if (pagePackBytes.IsValid() == false)
    {
        return RegionalTerrainStatus::Malformed;
    }
    const BorrowedView<const surface::TerrainPageRecord> records = manifest.GetPageRecords();
    uint64 totalBytes = 0;
    for (usize index = 0; index < records.GetSize(); ++index)
    {
        const surface::TerrainPageRecord& record = records[index];
        if (record.ByteOffset != totalBytes || record.ByteSize > pagePackBytes.GetSize() - record.ByteOffset)
        {
            return RegionalTerrainStatus::Malformed;
        }
        totalBytes += record.ByteSize;
    }
    if (totalBytes != pagePackBytes.GetSize())
    {
        return RegionalTerrainStatus::Malformed;
    }
    Array<surface::TerrainPage> decoded;
    if (decoded.TryResize(records.GetSize()) == false)
    {
        return RegionalTerrainStatus::AllocationFailed;
    }
    for (usize index = 0; index < records.GetSize(); ++index)
    {
        const surface::TerrainPageRecord& record = records[index];
        const BorrowedView<const uint8> pageBytes{pagePackBytes.GetDataOrNull() + record.ByteOffset, record.ByteSize};
        const surface::TerrainCookStatus status =
            surface::TryReadTerrainPage(manifest, index, pageBytes, decoded[index]);
        if (status != surface::TerrainCookStatus::Success)
        {
            return status == surface::TerrainCookStatus::AllocationFailed ? RegionalTerrainStatus::AllocationFailed
                                                                          : RegionalTerrainStatus::Malformed;
        }
    }
    outPages = Move(decoded);
    return RegionalTerrainStatus::Success;
}

[[nodiscard]] RegionalTerrainStatus ReadDomainHeight(const surface::TerrainManifest& manifest,
                                                     BorrowedView<const surface::TerrainPage> pages,
                                                     GridSample sample,
                                                     float64& outHeightMetres) noexcept
{
    const surface::TerrainRevisionLayout& layout = manifest.GetLayout();
    const uint32 cells = layout.CellsPerPage;
    const uint32 pageColumn = math::Min(sample.Column / cells, layout.PagesX - 1);
    const uint32 pageRow = math::Min(sample.Row / cells, layout.PagesZ - 1);
    const usize pageIndex = (static_cast<usize>(pageRow) * layout.PagesX) + pageColumn;
    if (pageIndex >= pages.GetSize())
    {
        return RegionalTerrainStatus::Malformed;
    }
    const int32 localColumn = static_cast<int32>(sample.Column - (pageColumn * cells));
    const int32 localRow = static_cast<int32>(sample.Row - (pageRow * cells));
    if (surface::TryGetTerrainPageHeight(pages[pageIndex], localColumn, localRow, outHeightMetres) !=
        surface::TerrainCookStatus::Success)
    {
        return RegionalTerrainStatus::Malformed;
    }
    return RegionalTerrainStatus::Success;
}

[[nodiscard]] RegionalTerrainStatus SampleTierHeight(const TierView& tier,
                                                     HorizontalPoint point,
                                                     RegionalTerrainZone zone,
                                                     RegionalTerrainSample& outSample) noexcept
{
    const surface::TerrainRevisionLayout& layout = tier.ManifestOrNull->GetLayout();
    const float64 spacing = static_cast<float64>(layout.SpacingMetres);
    const uint32 halfSampleIndex = tier.SamplesPerSide / 2;
    const float64 halfSamples = static_cast<float64>(halfSampleIndex);
    const float64 maxCell = static_cast<float64>(tier.SamplesPerSide - 1);
    const float64 domainX = math::Clamp((point.XMetres / spacing) + halfSamples, 0.0, maxCell);
    const float64 domainZ = math::Clamp((point.ZMetres / spacing) + halfSamples, 0.0, maxCell);
    const uint32 cells = layout.CellsPerPage;
    const uint32 pageColumn =
        math::Min(static_cast<uint32>(math::Floor(domainX / static_cast<float64>(cells))), layout.PagesX - 1);
    const uint32 pageRow =
        math::Min(static_cast<uint32>(math::Floor(domainZ / static_cast<float64>(cells))), layout.PagesZ - 1);
    const usize pageIndex = (static_cast<usize>(pageRow) * layout.PagesX) + pageColumn;
    if (pageIndex >= tier.Pages.GetSize())
    {
        return RegionalTerrainStatus::Malformed;
    }
    const float64 localX =
        math::Clamp(domainX - static_cast<float64>(pageColumn * cells), 0.0, static_cast<float64>(cells));
    const float64 localZ =
        math::Clamp(domainZ - static_cast<float64>(pageRow * cells), 0.0, static_cast<float64>(cells));
    surface::TerrainSurfaceSample surfaceSample;
    if (surface::TrySampleTerrainTile(tier.Pages[pageIndex].GetTile(), localX, localZ, surfaceSample) !=
        surface::TerrainTileStatus::Success)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    outSample =
    {
        .HeightMetres = surfaceSample.HeightMetres,
        .NormalWorld = surfaceSample.NormalTerrain,
        .Zone = zone,
    };
    return RegionalTerrainStatus::Success;
}

[[nodiscard]] bool TryIntersectTriangleTwoSided(const RaySegment& ray,
                                                const TriangleVertices& triangle,
                                                float64& outDistanceMetres,
                                                math::Vector3d& outNormalWorld) noexcept
{
    const math::Vector3d edge1 = triangle.Second - triangle.First;
    const math::Vector3d edge2 = triangle.Third - triangle.First;
    const math::Vector3d pvec = math::Cross(ray.DirectionWorld, edge2);
    const float64 determinant = math::Dot(edge1, pvec);
    if (math::Abs(determinant) <= TRIANGLE_INTERSECTION_EPSILON)
    {
        return false;
    }
    const float64 inverseDeterminant = 1.0 / determinant;
    const math::Vector3d tvec = ray.OriginWorld - triangle.First;
    const float64 barycentricU = math::Dot(tvec, pvec) * inverseDeterminant;
    if (barycentricU < 0.0 || barycentricU > 1.0)
    {
        return false;
    }
    const math::Vector3d qvec = math::Cross(tvec, edge1);
    const float64 barycentricV = math::Dot(ray.DirectionWorld, qvec) * inverseDeterminant;
    if (barycentricV < 0.0 || barycentricU + barycentricV > 1.0)
    {
        return false;
    }
    const float64 distance = math::Dot(edge2, qvec) * inverseDeterminant;
    if (distance < 0.0 || distance > ray.MaxDistanceMetres)
    {
        return false;
    }
    const math::Vector3d normal = math::Cross(edge1, edge2);
    const float64 length = math::Length(normal);
    if (length <= 0.0 || math::IsFinite(length) == false)
    {
        return false;
    }
    outDistanceMetres = distance;
    outNormalWorld = normal * (1.0 / length);
    return true;
}

[[nodiscard]] bool SegmentOverlapsHorizontalBox(const RaySegment& ray, const HorizontalBox& box) noexcept
{
    const float64 endX = ray.OriginWorld.X + (ray.DirectionWorld.X * ray.MaxDistanceMetres);
    const float64 endZ = ray.OriginWorld.Z + (ray.DirectionWorld.Z * ray.MaxDistanceMetres);
    const float64 segMinX = math::Min(ray.OriginWorld.X, endX);
    const float64 segMaxX = math::Max(ray.OriginWorld.X, endX);
    const float64 segMinZ = math::Min(ray.OriginWorld.Z, endZ);
    const float64 segMaxZ = math::Max(ray.OriginWorld.Z, endZ);
    return segMaxX >= box.MinX && segMinX <= box.MaxX && segMaxZ >= box.MinZ && segMinZ <= box.MaxZ;
}

[[nodiscard]] RegionalTerrainStatus
RaycastCoarsePageOutsideHole(const CoarsePageQuery& query, const RaySegment& ray, RaycastState& inoutState) noexcept
{
    const surface::TerrainPage& page = *query.PageOrNull;
    const float64 spacing = static_cast<float64>(query.Axis.SpacingMetres);
    RaySegment activeRay = ray;
    for (uint32 localZ = 0; localZ < query.CellsPerPage; ++localZ)
    {
        const uint32 globalZ = query.Origin.Row + localZ;
        for (uint32 localX = 0; localX < query.CellsPerPage; ++localX)
        {
            const uint32 globalX = query.Origin.Column + localX;
            const bool isInsideHole = globalX >= query.Ring.OuterFirst && globalX < query.Ring.OuterLast &&
                                      globalZ >= query.Ring.OuterFirst && globalZ < query.Ring.OuterLast;
            if (isInsideHole == true)
            {
                continue;
            }
            if (inoutState.RemainingBudget == 0)
            {
                return RegionalTerrainStatus::BudgetExceeded;
            }
            --inoutState.RemainingBudget;
            float64 h00 = 0;
            float64 h10 = 0;
            float64 h01 = 0;
            float64 h11 = 0;
            if (surface::TryGetTerrainPageHeight(page, static_cast<int32>(localX), static_cast<int32>(localZ), h00) !=
                    surface::TerrainCookStatus::Success ||
                surface::TryGetTerrainPageHeight(page,
                                                 static_cast<int32>(localX + 1),
                                                 static_cast<int32>(localZ),
                                                 h10) != surface::TerrainCookStatus::Success ||
                surface::TryGetTerrainPageHeight(page,
                                                 static_cast<int32>(localX),
                                                 static_cast<int32>(localZ + 1),
                                                 h01) != surface::TerrainCookStatus::Success ||
                surface::TryGetTerrainPageHeight(page,
                                                 static_cast<int32>(localX + 1),
                                                 static_cast<int32>(localZ + 1),
                                                 h11) != surface::TerrainCookStatus::Success)
            {
                return RegionalTerrainStatus::Malformed;
            }
            const float64 minX = ComputeCenteredCoordinate(globalX, query.Axis);
            const float64 minZ = ComputeCenteredCoordinate(globalZ, query.Axis);
            const float64 maxX = minX + spacing;
            const float64 maxZ = minZ + spacing;
            const math::Vector3d p00{minX, h00, minZ};
            const math::Vector3d p10{maxX, h10, minZ};
            const math::Vector3d p01{minX, h01, maxZ};
            const math::Vector3d p11{maxX, h11, maxZ};
            float64 distance = 0;
            math::Vector3d normal;
            // Fixed (0,0)-(1,1) diagonal with upward winding, matching TryExportTerrainTileMesh and region.py.
            if (TryIntersectTriangleTwoSided(activeRay, {p00, p11, p10}, distance, normal) == true &&
                (inoutState.HasHit == false || distance < inoutState.BestHit.DistanceMetres))
            {
                inoutState.HasHit = true;
                activeRay.MaxDistanceMetres = distance;
                inoutState.BestHit =
                {
                    .DistanceMetres = distance,
                    .PositionWorld = activeRay.OriginWorld + (activeRay.DirectionWorld * distance),
                    .NormalWorld = normal,
                    .Zone = RegionalTerrainZone::Coarse,
                };
            }
            if (TryIntersectTriangleTwoSided(activeRay, {p00, p01, p11}, distance, normal) == true &&
                (inoutState.HasHit == false || distance < inoutState.BestHit.DistanceMetres))
            {
                inoutState.HasHit = true;
                activeRay.MaxDistanceMetres = distance;
                inoutState.BestHit =
                {
                    .DistanceMetres = distance,
                    .PositionWorld = activeRay.OriginWorld + (activeRay.DirectionWorld * distance),
                    .NormalWorld = normal,
                    .Zone = RegionalTerrainZone::Coarse,
                };
            }
        }
    }
    return RegionalTerrainStatus::Success;
}
} // namespace

RegionalTerrainStatus TryBuildRegionalTransitionStrip(const surface::TerrainManifest& fineManifest,
                                                      BorrowedView<const surface::TerrainPage> finePages,
                                                      const surface::TerrainManifest& coarseManifest,
                                                      BorrowedView<const surface::TerrainPage> coarsePages,
                                                      RegionalTerrainRing ring,
                                                      Array<math::Vector3>& outPositionsWorld,
                                                      Array<uint32>& outIndices) noexcept
{
    DomainBounds bounds;
    const RegionalTerrainStatus validation = ValidatePair(fineManifest, coarseManifest, ring, bounds);
    if (validation != RegionalTerrainStatus::Success)
    {
        return validation;
    }
    if (finePages.IsValid() == false || coarsePages.IsValid() == false ||
        finePages.GetSize() != fineManifest.GetPageRecords().GetSize() ||
        coarsePages.GetSize() != coarseManifest.GetPageRecords().GetSize())
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    const surface::TerrainRevisionLayout& fineLayout = fineManifest.GetLayout();
    const surface::TerrainRevisionLayout& coarseLayout = coarseManifest.GetLayout();
    const CenteredAxis fineAxis{bounds.FineSamples, fineLayout.SpacingMetres};
    const CenteredAxis coarseAxis{bounds.CoarseSamples, coarseLayout.SpacingMetres};
    const uint32 innerEdges = bounds.FineSamples - 1;
    const uint32 outerSide = (ring.OuterLast - ring.OuterFirst) + 1;
    const uint32 outerEdges = outerSide - 1;
    const usize innerVertexCount = static_cast<usize>(RING_SIDE_COUNT) * innerEdges;
    const usize outerVertexCount = static_cast<usize>(RING_SIDE_COUNT) * outerEdges;
    const usize totalVertices = innerVertexCount + outerVertexCount;
    const usize stripTriangles =
        static_cast<usize>(RING_SIDE_COUNT) * (static_cast<usize>(innerEdges) + static_cast<usize>(outerEdges));
    const usize totalIndices = stripTriangles * CORNERS_PER_TRIANGLE;
    if (totalVertices > MAX_INDEX_VALUE)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    Array<math::Vector3> positions;
    Array<uint32> indices;
    if (positions.TryResize(totalVertices) == false || indices.TryEnsureCapacity(totalIndices) == false)
    {
        return RegionalTerrainStatus::AllocationFailed;
    }
    for (uint32 turn = 0; turn < RING_SIDE_COUNT; ++turn)
    {
        for (uint32 step = 0; step < innerEdges; ++step)
        {
            const RingCursor cursor{turn, step};
            const GridSample sample = GetRingSample(bounds.FineSamples, cursor);
            float64 heightMetres = 0;
            const RegionalTerrainStatus status = ReadDomainHeight(fineManifest, finePages, sample, heightMetres);
            if (status != RegionalTerrainStatus::Success)
            {
                return status;
            }
            const math::Vector3 position{
                static_cast<float32>(ComputeCenteredCoordinate(sample.Column, fineAxis)),
                static_cast<float32>(heightMetres),
                static_cast<float32>(ComputeCenteredCoordinate(sample.Row, fineAxis)),
            };
            if (IsWithinCollisionRange(position) == false)
            {
                return RegionalTerrainStatus::InvalidArgument;
            }
            positions[GetRingVertexIndex(innerEdges, cursor)] = position;
        }
        for (uint32 step = 0; step < outerEdges; ++step)
        {
            const RingCursor cursor{turn, step};
            const GridSample localSample = GetRingSample(outerSide, cursor);
            const GridSample coarseSample{ring.OuterFirst + localSample.Column, ring.OuterFirst + localSample.Row};
            float64 heightMetres = 0;
            const RegionalTerrainStatus status =
                ReadDomainHeight(coarseManifest, coarsePages, coarseSample, heightMetres);
            if (status != RegionalTerrainStatus::Success)
            {
                return status;
            }
            const math::Vector3 position{
                static_cast<float32>(ComputeCenteredCoordinate(coarseSample.Column, coarseAxis)),
                static_cast<float32>(heightMetres),
                static_cast<float32>(ComputeCenteredCoordinate(coarseSample.Row, coarseAxis)),
            };
            if (IsWithinCollisionRange(position) == false)
            {
                return RegionalTerrainStatus::InvalidArgument;
            }
            positions[innerVertexCount + GetRingVertexIndex(outerEdges, cursor)] = position;
        }
    }
    const uint32 outerOffset = static_cast<uint32>(innerVertexCount);
    for (uint32 turn = 0; turn < RING_SIDE_COUNT; ++turn)
    {
        uint32 innerStep = 0;
        uint32 outerStep = 0;
        while (innerStep < innerEdges || outerStep < outerEdges)
        {
            const uint32 innerA = GetRingVertexIndex(innerEdges, {turn, innerStep});
            const uint32 outerB = outerOffset + GetRingVertexIndex(outerEdges, {turn, outerStep});
            const uint64 nextInnerScaled = static_cast<uint64>(innerStep + 1) * static_cast<uint64>(outerEdges);
            const uint64 nextOuterScaled = static_cast<uint64>(outerStep + 1) * static_cast<uint64>(innerEdges);
            if (innerStep < innerEdges && (outerStep == outerEdges || nextInnerScaled <= nextOuterScaled))
            {
                const uint32 innerNext = GetRingVertexIndex(innerEdges, {turn, innerStep + 1});
                indices.Add(innerA);
                indices.Add(innerNext);
                indices.Add(outerB);
                ++innerStep;
            }
            else
            {
                const uint32 outerNext = outerOffset + GetRingVertexIndex(outerEdges, {turn, outerStep + 1});
                indices.Add(innerA);
                indices.Add(outerNext);
                indices.Add(outerB);
                ++outerStep;
            }
        }
    }
    outPositionsWorld = Move(positions);
    outIndices = Move(indices);
    return RegionalTerrainStatus::Success;
}

RegionalTerrainStatus RegionalTerrainCollision::TryInitialize(const RegionalTerrainSource& source) noexcept
{
    surface::TerrainManifest fineManifest;
    const surface::TerrainCookStatus fineManifestStatus =
        surface::TryReadTerrainManifest(source.FineManifestBytes, fineManifest);
    if (fineManifestStatus != surface::TerrainCookStatus::Success)
    {
        return fineManifestStatus == surface::TerrainCookStatus::AllocationFailed
                   ? RegionalTerrainStatus::AllocationFailed
                   : RegionalTerrainStatus::Malformed;
    }
    surface::TerrainManifest coarseManifest;
    const surface::TerrainCookStatus coarseManifestStatus =
        surface::TryReadTerrainManifest(source.CoarseManifestBytes, coarseManifest);
    if (coarseManifestStatus != surface::TerrainCookStatus::Success)
    {
        return coarseManifestStatus == surface::TerrainCookStatus::AllocationFailed
                   ? RegionalTerrainStatus::AllocationFailed
                   : RegionalTerrainStatus::Malformed;
    }
    DomainBounds bounds;
    const RegionalTerrainStatus pairStatus = ValidatePair(fineManifest, coarseManifest, source.Ring, bounds);
    if (pairStatus != RegionalTerrainStatus::Success)
    {
        return pairStatus;
    }
    Array<surface::TerrainPage> finePages;
    const RegionalTerrainStatus fineDecodeStatus = DecodeAllPages(fineManifest, source.FinePagePackBytes, finePages);
    if (fineDecodeStatus != RegionalTerrainStatus::Success)
    {
        return fineDecodeStatus;
    }
    Array<surface::TerrainPage> coarsePages;
    const RegionalTerrainStatus coarseDecodeStatus =
        DecodeAllPages(coarseManifest, source.CoarsePagePackBytes, coarsePages);
    if (coarseDecodeStatus != RegionalTerrainStatus::Success)
    {
        return coarseDecodeStatus;
    }
    Array<math::Vector3> stripPositions;
    Array<uint32> stripIndices;
    const RegionalTerrainStatus stripStatus = TryBuildRegionalTransitionStrip(fineManifest,
                                                                              finePages.AsView(),
                                                                              coarseManifest,
                                                                              coarsePages.AsView(),
                                                                              source.Ring,
                                                                              stripPositions,
                                                                              stripIndices);
    if (stripStatus != RegionalTerrainStatus::Success)
    {
        return stripStatus;
    }
    collision::TriangleMesh stripMesh;
    const collision::TriangleMeshCookResult cookResult =
        collision::TriangleMesh::TryCook({stripPositions.AsView(), stripIndices.AsView()}, {}, stripMesh);
    if (cookResult.Result == collision::Status::AllocationFailure)
    {
        return RegionalTerrainStatus::AllocationFailed;
    }
    if (cookResult.Result != collision::Status::Success)
    {
        return RegionalTerrainStatus::CollisionFailed;
    }
    const math::Aabb3 stripBounds = stripMesh.GetBoundsMesh();
    const surface::TerrainRevisionLayout& fineLayout = fineManifest.GetLayout();
    const surface::TerrainRevisionLayout& coarseLayout = coarseManifest.GetLayout();
    mMetrics =
    {
        .FineSamplesPerSide = bounds.FineSamples,
        .CoarseSamplesPerSide = bounds.CoarseSamples,
        .FineSpacingMetres = fineLayout.SpacingMetres,
        .CoarseSpacingMetres = coarseLayout.SpacingMetres,
        .FinePageCount = finePages.GetSize(),
        .CoarsePageCount = coarsePages.GetSize(),
        .FineCookedBytes = source.FineManifestBytes.GetSize() + source.FinePagePackBytes.GetSize(),
        .CoarseCookedBytes = source.CoarseManifestBytes.GetSize() + source.CoarsePagePackBytes.GetSize(),
        .StripTriangleCount = stripMesh.GetTriangleCount(),
        .FineHalfExtentMetres = bounds.FineHalfExtentMetres,
        .TransitionHalfExtentMetres = bounds.TransitionHalfExtentMetres,
        .CoarseHalfExtentMetres = bounds.CoarseHalfExtentMetres,
    };
    mFineManifest = Move(fineManifest);
    mCoarseManifest = Move(coarseManifest);
    mFinePages = Move(finePages);
    mCoarsePages = Move(coarsePages);
    mStripMesh = Move(stripMesh);
    mRing = source.Ring;
    mStripMinHeightMetres = static_cast<float64>(stripBounds.Min.Y);
    mStripMaxHeightMetres = static_cast<float64>(stripBounds.Max.Y);
    return RegionalTerrainStatus::Success;
}

RegionalTerrainStatus RegionalTerrainCollision::sampleFineHeight(float64 xMetres,
                                                                 float64 zMetres,
                                                                 RegionalTerrainSample& outSample) const noexcept
{
    const TierView tier{&mFineManifest, mFinePages.AsView(), mMetrics.FineSamplesPerSide};
    return SampleTierHeight(tier, {xMetres, zMetres}, RegionalTerrainZone::Fine, outSample);
}

RegionalTerrainStatus RegionalTerrainCollision::sampleCoarseHeight(float64 xMetres,
                                                                   float64 zMetres,
                                                                   RegionalTerrainSample& outSample) const noexcept
{
    const TierView tier{&mCoarseManifest, mCoarsePages.AsView(), mMetrics.CoarseSamplesPerSide};
    return SampleTierHeight(tier, {xMetres, zMetres}, RegionalTerrainZone::Coarse, outSample);
}

RegionalTerrainStatus RegionalTerrainCollision::sampleStripHeight(float64 xMetres,
                                                                  float64 zMetres,
                                                                  RegionalTerrainSample& outSample) const noexcept
{
    const float64 originY = mStripMaxHeightMetres + STRIP_RAY_MARGIN_METRES;
    const float64 maxDistance = (mStripMaxHeightMetres - mStripMinHeightMetres) + (2.0 * STRIP_RAY_MARGIN_METRES);
    const collision::RaycastInput input
    {
        .OriginMesh = {xMetres, originY, zMetres},
        .DirectionMesh = {0.0, -1.0, 0.0},
        .MaxDistanceMeters = maxDistance,
        .FacePolicy = collision::TriangleFacePolicy::TwoSided,
        .Traversal = collision::QueryTraversal::Hierarchy,
    };
    collision::RaycastResult result;
    if (mStripMesh.RaycastClosest(input, result) != collision::Status::Success)
    {
        return RegionalTerrainStatus::CollisionFailed;
    }
    if (result.HasHit == false)
    {
        return RegionalTerrainStatus::Miss;
    }
    outSample =
    {
        .HeightMetres = result.PositionMesh.Y,
        .NormalWorld = result.NormalMesh,
        .Zone = RegionalTerrainZone::TransitionStrip,
    };
    return RegionalTerrainStatus::Success;
}

RegionalTerrainStatus RegionalTerrainCollision::TrySampleHeight(float64 xMetres,
                                                                float64 zMetres,
                                                                RegionalTerrainSample& outSample) const noexcept
{
    if (IsInitialized() == false || math::IsFinite(xMetres) == false || math::IsFinite(zMetres) == false)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    const float64 radius = math::Max(math::Abs(xMetres), math::Abs(zMetres));
    if (radius > mMetrics.CoarseHalfExtentMetres)
    {
        return RegionalTerrainStatus::OutsideDomain;
    }
    if (radius <= mMetrics.FineHalfExtentMetres)
    {
        return sampleFineHeight(xMetres, zMetres, outSample);
    }
    if (radius <= mMetrics.TransitionHalfExtentMetres)
    {
        return sampleStripHeight(xMetres, zMetres, outSample);
    }
    return sampleCoarseHeight(xMetres, zMetres, outSample);
}

RegionalTerrainStatus RegionalTerrainCollision::TryRaycast(const math::Vector3d& originWorld,
                                                           const math::Vector3d& directionWorld,
                                                           float64 maxDistanceMetres,
                                                           usize cellBudget,
                                                           RegionalTerrainHit& outHit) const noexcept
{
    if (IsInitialized() == false || IsFiniteVector(originWorld) == false || IsFiniteVector(directionWorld) == false ||
        math::IsFinite(maxDistanceMetres) == false || maxDistanceMetres < 0.0 || cellBudget == 0)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    const float64 lengthSquared = math::Dot(directionWorld, directionWorld);
    if (lengthSquared <= DIRECTION_EPSILON_SQUARED || math::IsFinite(lengthSquared) == false)
    {
        return RegionalTerrainStatus::InvalidArgument;
    }
    const math::Vector3d direction = directionWorld * (1.0 / math::Sqrt(lengthSquared));
    RaycastState state{ .RemainingBudget = cellBudget };
    float64 bestDistance = maxDistanceMetres;

    // 1. Transition strip BVH query, clipped to the strip AABB in float64 so long rays and distant origins still
    //    test the strip instead of silently omitting it.
    ClippedInterval stripInterval;
    const RaySegment fullSegment{originWorld, direction, maxDistanceMetres};
    if (TryClipRayToAabb(fullSegment, mStripMesh.GetBoundsMesh(), STRIP_CLIP_MARGIN_METRES, stripInterval) == true)
    {
        if (maxDistanceMetres == 0.0)
        {
            RegionalTerrainSample contactSample;
            if (sampleStripHeight(originWorld.X, originWorld.Z, contactSample) == RegionalTerrainStatus::Success &&
                math::Abs(contactSample.HeightMetres - originWorld.Y) <= STRIP_CONTACT_TOLERANCE_METRES)
            {
                state.HasHit = true;
                bestDistance = 0.0;
                state.BestHit =
                {
                    .DistanceMetres = 0.0,
                    .PositionWorld = originWorld,
                    .NormalWorld = contactSample.NormalWorld,
                    .Zone = RegionalTerrainZone::TransitionStrip,
                };
            }
        }
        else
        {
            const math::Vector3d clippedOrigin = originWorld + (direction * stripInterval.EnterMetres);
            const float64 clippedLength = stripInterval.ExitMetres - stripInterval.EnterMetres;
            if (clippedLength > static_cast<float64>(collision::MAX_QUERY_DISTANCE_METERS) ||
                IsWithinCollisionRange({static_cast<float32>(clippedOrigin.X),
                                        static_cast<float32>(clippedOrigin.Y),
                                        static_cast<float32>(clippedOrigin.Z)}) == false)
            {
                return RegionalTerrainStatus::InvalidArgument;
            }
            if (clippedLength > 0.0)
            {
                const collision::RaycastInput stripInput
                {
                    .OriginMesh = clippedOrigin,
                    .DirectionMesh = direction,
                    .MaxDistanceMeters = clippedLength,
                    .FacePolicy = collision::TriangleFacePolicy::TwoSided,
                    .Traversal = collision::QueryTraversal::Hierarchy,
                };
                collision::RaycastResult stripResult;
                const collision::Status stripQueryStatus = mStripMesh.RaycastClosest(stripInput, stripResult);
                if (stripQueryStatus != collision::Status::Success)
                {
                    return RegionalTerrainStatus::CollisionFailed;
                }
                if (stripResult.HasHit == true)
                {
                    const float64 totalDistance = stripInterval.EnterMetres + stripResult.DistanceMeters;
                    if (totalDistance <= bestDistance)
                    {
                        state.HasHit = true;
                        bestDistance = totalDistance;
                        state.BestHit =
                        {
                            .DistanceMetres = totalDistance,
                            .PositionWorld = stripResult.PositionMesh,
                            .NormalWorld = stripResult.NormalMesh,
                            .Zone = RegionalTerrainZone::TransitionStrip,
                        };
                    }
                }
            }
        }
    }

    // 2. Fine revision pages (native resolution inside the centred fine footprint).
    const surface::TerrainRevisionLayout& fineLayout = mFineManifest.GetLayout();
    const CenteredAxis fineAxis{mMetrics.FineSamplesPerSide, fineLayout.SpacingMetres};
    const float64 fineSpacing = static_cast<float64>(fineLayout.SpacingMetres);
    const float64 finePageSpan = static_cast<float64>(fineLayout.CellsPerPage) * fineSpacing;
    for (uint32 pageRow = 0; pageRow < fineLayout.PagesZ; ++pageRow)
    {
        const float64 pageMinZ = ComputeCenteredCoordinate(pageRow * fineLayout.CellsPerPage, fineAxis);
        for (uint32 pageColumn = 0; pageColumn < fineLayout.PagesX; ++pageColumn)
        {
            const float64 pageMinX = ComputeCenteredCoordinate(pageColumn * fineLayout.CellsPerPage, fineAxis);
            const RaySegment activeSegment{originWorld, direction, bestDistance};
            const HorizontalBox box{pageMinX, pageMinX + finePageSpan, pageMinZ, pageMinZ + finePageSpan};
            if (SegmentOverlapsHorizontalBox(activeSegment, box) == false)
            {
                continue;
            }
            const usize pageIndex = (static_cast<usize>(pageRow) * fineLayout.PagesX) + pageColumn;
            const surface::TerrainTileRay tileRay
            {
                .OriginTile = {originWorld.X - pageMinX, originWorld.Y, originWorld.Z - pageMinZ},
                .DirectionTerrain = direction,
                .MaximumDistanceMetres = bestDistance,
            };
            const usize requiredCells = ComputeTileRayCellCount(mFinePages[pageIndex].GetTile(), tileRay);
            if (requiredCells > state.RemainingBudget)
            {
                return RegionalTerrainStatus::BudgetExceeded;
            }
            surface::TerrainTileHit tileHit;
            const surface::TerrainTileStatus tileStatus =
                surface::TryRaycastTerrainTile(mFinePages[pageIndex].GetTile(),
                                               tileRay,
                                               state.RemainingBudget,
                                               tileHit);
            if (tileStatus == surface::TerrainTileStatus::BudgetExceeded)
            {
                return RegionalTerrainStatus::BudgetExceeded;
            }
            state.RemainingBudget -= requiredCells;
            if (tileStatus == surface::TerrainTileStatus::Success &&
                (state.HasHit == false || tileHit.DistanceMetres < state.BestHit.DistanceMetres))
            {
                state.HasHit = true;
                bestDistance = tileHit.DistanceMetres;
                state.BestHit =
                {
                    .DistanceMetres = tileHit.DistanceMetres,
                    .PositionWorld = {tileHit.PositionTile.X + pageMinX,
                                      tileHit.PositionTile.Y,
                                      tileHit.PositionTile.Z + pageMinZ},
                    .NormalWorld = tileHit.NormalTerrain,
                    .Zone = RegionalTerrainZone::Fine,
                };
            }
        }
    }

    // 3. Coarse revision pages outside [OuterFirst, OuterLast).
    const surface::TerrainRevisionLayout& coarseLayout = mCoarseManifest.GetLayout();
    const CenteredAxis coarseAxis{mMetrics.CoarseSamplesPerSide, coarseLayout.SpacingMetres};
    const float64 coarseSpacing = static_cast<float64>(coarseLayout.SpacingMetres);
    const float64 coarsePageSpan = static_cast<float64>(coarseLayout.CellsPerPage) * coarseSpacing;
    for (uint32 pageRow = 0; pageRow < coarseLayout.PagesZ; ++pageRow)
    {
        const uint32 pageOriginZ = pageRow * coarseLayout.CellsPerPage;
        const uint32 pageEndZ = pageOriginZ + coarseLayout.CellsPerPage;
        const float64 pageMinZ = ComputeCenteredCoordinate(pageOriginZ, coarseAxis);
        for (uint32 pageColumn = 0; pageColumn < coarseLayout.PagesX; ++pageColumn)
        {
            const uint32 pageOriginX = pageColumn * coarseLayout.CellsPerPage;
            const uint32 pageEndX = pageOriginX + coarseLayout.CellsPerPage;
            const bool isFullyInsideHole = pageOriginX >= mRing.OuterFirst && pageEndX <= mRing.OuterLast &&
                                           pageOriginZ >= mRing.OuterFirst && pageEndZ <= mRing.OuterLast;
            if (isFullyInsideHole == true)
            {
                continue;
            }
            const float64 pageMinX = ComputeCenteredCoordinate(pageOriginX, coarseAxis);
            const RaySegment activeSegment{originWorld, direction, bestDistance};
            const HorizontalBox box{pageMinX, pageMinX + coarsePageSpan, pageMinZ, pageMinZ + coarsePageSpan};
            if (SegmentOverlapsHorizontalBox(activeSegment, box) == false)
            {
                continue;
            }
            const usize pageIndex = (static_cast<usize>(pageRow) * coarseLayout.PagesX) + pageColumn;
            const bool isDisjointFromHole = pageEndX <= mRing.OuterFirst || pageOriginX >= mRing.OuterLast ||
                                            pageEndZ <= mRing.OuterFirst || pageOriginZ >= mRing.OuterLast;
            if (isDisjointFromHole == true)
            {
                const surface::TerrainTileRay tileRay
                {
                    .OriginTile = {originWorld.X - pageMinX, originWorld.Y, originWorld.Z - pageMinZ},
                    .DirectionTerrain = direction,
                    .MaximumDistanceMetres = bestDistance,
                };
                const usize requiredCells = ComputeTileRayCellCount(mCoarsePages[pageIndex].GetTile(), tileRay);
                if (requiredCells > state.RemainingBudget)
                {
                    return RegionalTerrainStatus::BudgetExceeded;
                }
                surface::TerrainTileHit tileHit;
                const surface::TerrainTileStatus tileStatus =
                    surface::TryRaycastTerrainTile(mCoarsePages[pageIndex].GetTile(),
                                                   tileRay,
                                                   state.RemainingBudget,
                                                   tileHit);
                if (tileStatus == surface::TerrainTileStatus::BudgetExceeded)
                {
                    return RegionalTerrainStatus::BudgetExceeded;
                }
                state.RemainingBudget -= requiredCells;
                if (tileStatus == surface::TerrainTileStatus::Success &&
                    (state.HasHit == false || tileHit.DistanceMetres < state.BestHit.DistanceMetres))
                {
                    state.HasHit = true;
                    bestDistance = tileHit.DistanceMetres;
                    state.BestHit =
                    {
                        .DistanceMetres = tileHit.DistanceMetres,
                        .PositionWorld = {tileHit.PositionTile.X + pageMinX,
                                          tileHit.PositionTile.Y,
                                          tileHit.PositionTile.Z + pageMinZ},
                        .NormalWorld = tileHit.NormalTerrain,
                        .Zone = RegionalTerrainZone::Coarse,
                    };
                }
            }
            else
            {
                const CoarsePageQuery query
                {
                    .PageOrNull = &mCoarsePages[pageIndex],
                    .Origin = {pageOriginX, pageOriginZ},
                    .CellsPerPage = coarseLayout.CellsPerPage,
                    .Axis = coarseAxis,
                    .Ring = mRing,
                };
                const RegionalTerrainStatus holeStatus = RaycastCoarsePageOutsideHole(query, activeSegment, state);
                if (holeStatus != RegionalTerrainStatus::Success)
                {
                    return holeStatus;
                }
                if (state.HasHit == true)
                {
                    bestDistance = state.BestHit.DistanceMetres;
                }
            }
        }
    }
    if (state.HasHit == false)
    {
        return RegionalTerrainStatus::Miss;
    }
    outHit = state.BestHit;
    return RegionalTerrainStatus::Success;
}
} // namespace ludus::gameplay::terrain
