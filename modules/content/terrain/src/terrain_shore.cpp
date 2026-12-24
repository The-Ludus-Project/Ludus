// Shorelines by marching over the two triangles of each grid cell. A triangle with both lake and dry corners holds
// one directed piece of shore between two of its edges; the neighbouring triangle continues it from the shared edge.

#include "internal/terrain_shore.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain::internal
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;

constexpr uint32 TRIANGLE_CORNERS = 3;
/// Edges owned by each sample: to the next column, to the next row, and the diagonal between those two samples.
constexpr uint32 EDGES_PER_SAMPLE = 3;
constexpr uint32 NO_EDGE = 0xffffffffU;

struct Edge final
{
    uint32 First = 0;
    uint32 Second = 0;
};

[[nodiscard]] uint32 GetEdgeIndex(const TerrainFieldGrid& grid, uint32 first, uint32 second) noexcept
{
    const uint32 low = math::Min(first, second);
    const uint32 high = math::Max(first, second);
    if (high == low + 1)
    {
        return low * EDGES_PER_SAMPLE;
    }
    // A diagonal joins column + 1 to row + 1 and belongs to the cell's first sample.
    return high == low + grid.Columns ? low * EDGES_PER_SAMPLE + 1 : (low - 1) * EDGES_PER_SAMPLE + 2;
}

[[nodiscard]] Edge GetEdge(const TerrainFieldGrid& grid, uint32 edge) noexcept
{
    const uint32 sample = edge / EDGES_PER_SAMPLE;
    switch (edge % EDGES_PER_SAMPLE)
    {
        case 0:
            return { .First = sample, .Second = sample + 1 };
        case 1:
            return { .First = sample, .Second = sample + grid.Columns };
        default:
            return { .First = sample + 1, .Second = sample + grid.Columns };
    }
}

/// Shore pieces of one solve, keyed by the edge each piece starts on.
class ShoreTracer final
{
public:
    ShoreTracer(const TerrainFieldGrid& grid,
                BorrowedView<const float32> groundMetres,
                BorrowedView<const uint32> lakeOfSample,
                TerrainWaterways& inoutWaterways) noexcept
        : mGrid(grid), mGround(groundMetres), mLakeOf(lakeOfSample), mWaterways(inoutWaterways)
    {
    }

    [[nodiscard]] bool TryTrace() noexcept
    {
        const usize edges = GetTerrainSampleCount(mGrid) * EDGES_PER_SAMPLE;
        if (mNext.TryResize(edges, NO_EDGE) == false || mHasPrevious.TryResize(edges, 0) == false)
        {
            return false;
        }
        for (uint32 z = 0; z + 1 < mGrid.Rows; ++z)
        {
            for (uint32 x = 0; x + 1 < mGrid.Columns; ++x)
            {
                const uint32 corner = z * mGrid.Columns + x;
                linkTriangle({corner, corner + 1, corner + mGrid.Columns});
                linkTriangle({corner + 1, corner + mGrid.Columns + 1, corner + mGrid.Columns});
            }
        }
        // Shores that end at the domain border start where nothing leads to them; the rest are closed.
        for (uint32 edge = 0; edge < edges; ++edge)
        {
            if (mNext[edge] != NO_EDGE && mHasPrevious[edge] == 0 && tryFollow(edge) == false)
            {
                return false;
            }
        }
        for (uint32 edge = 0; edge < edges; ++edge)
        {
            if (mNext[edge] != NO_EDGE && tryFollow(edge) == false)
            {
                return false;
            }
        }
        return true;
    }

private:
    [[nodiscard]] bool isLake(uint32 sample) const noexcept
    {
        return mLakeOf[sample] != TERRAIN_WATERWAY_NONE;
    }

    /// Both triangles of a cell list their corners in the same turn, so a shared edge runs opposite ways in its two
    /// triangles: where one piece ends, the neighbour's piece starts.
    void linkTriangle(const StaticArray<uint32, TRIANGLE_CORNERS>& corners) noexcept
    {
        uint32 leaving = NO_EDGE;
        uint32 entering = NO_EDGE;
        for (uint32 corner = 0; corner < TRIANGLE_CORNERS; ++corner)
        {
            const uint32 from = corners[corner];
            const uint32 to = corners[(corner + 1) % TRIANGLE_CORNERS];
            if (isLake(from) == true && isLake(to) == false)
            {
                leaving = GetEdgeIndex(mGrid, from, to);
            }
            if (isLake(from) == false && isLake(to) == true)
            {
                entering = GetEdgeIndex(mGrid, from, to);
            }
        }
        if (leaving != NO_EDGE)
        {
            mNext[leaving] = entering;
            mHasPrevious[entering] = 1;
        }
    }

    [[nodiscard]] bool tryFollow(uint32 start) noexcept
    {
        TerrainShoreLoop loop;
        loop.FirstPoint = static_cast<uint32>(mWaterways.ShorePointsMetres.GetSize());
        const Edge first = GetEdge(mGrid, start);
        loop.Lake = mLakeOf[isLake(first.First) == true ? first.First : first.Second];
        uint32 edge = start;
        bool isOpen = true;
        while (isOpen == true)
        {
            if (mWaterways.ShorePointsMetres.TryAdd(getShorePoint(edge)) == false)
            {
                return false;
            }
            const uint32 next = mNext[edge];
            mNext[edge] = NO_EDGE;
            loop.IsClosed = next == start;
            isOpen = next != NO_EDGE && next != start;
            edge = next;
        }
        loop.PointCount = static_cast<uint32>(mWaterways.ShorePointsMetres.GetSize()) - loop.FirstPoint;
        return mWaterways.ShoreLoops.TryAdd(loop);
    }

    [[nodiscard]] math::Vector2 getPosition(uint32 sample) const noexcept
    {
        const uint32 row = sample / mGrid.Columns;
        return {static_cast<float32>(sample % mGrid.Columns) * mGrid.SpacingXMetres,
                static_cast<float32>(row) * mGrid.SpacingZMetres};
    }

    /// Where the ground along an edge meets the lake level; the middle when the far end is under a river.
    [[nodiscard]] math::Vector2 getShorePoint(uint32 edge) const noexcept
    {
        const Edge ends = GetEdge(mGrid, edge);
        const bool isFirstLake = isLake(ends.First);
        const uint32 wet = isFirstLake == true ? ends.First : ends.Second;
        const uint32 dry = isFirstLake == true ? ends.Second : ends.First;
        const float32 level = mWaterways.Lakes[mLakeOf[wet]].LevelMetres;
        const float32 rise = mGround[dry] - mGround[wet];
        const float32 fraction =
            mGround[dry] >= level && rise > 0 ? math::Clamp((level - mGround[wet]) / rise, 0.0F, 1.0F) : 0.5F;
        const math::Vector2 wetPosition = getPosition(wet);
        return wetPosition + (getPosition(dry) - wetPosition) * fraction;
    }

    const TerrainFieldGrid& mGrid;
    BorrowedView<const float32> mGround;
    BorrowedView<const uint32> mLakeOf;
    TerrainWaterways& mWaterways;
    /// Edge that the piece starting on each edge ends on.
    Array<uint32> mNext;
    Array<uint8> mHasPrevious;
};
} // namespace

bool TryTraceTerrainShores(const TerrainFieldGrid& grid,
                           BorrowedView<const float32> groundMetres,
                           BorrowedView<const uint32> lakeOfSample,
                           TerrainWaterways& inoutWaterways) noexcept
{
    ShoreTracer tracer(grid, groundMetres, lakeOfSample, inoutWaterways);
    return tracer.TryTrace();
}
} // namespace ludus::content::terrain::internal
