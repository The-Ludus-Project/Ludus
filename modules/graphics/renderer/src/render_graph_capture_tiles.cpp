#include "internal/render_graph_capture_tiles.h"

#include <ludus/foundation/math/scalar.hpp>

// Design and measurements: docs/architecture/render-graph-frame-capture.md, "Column tiles for costly rows".
namespace ludus::graphics::renderer::internal
{
namespace
{
namespace math = foundation::math;
/// CaptureTilePlan::Cell::AtMost of a cell no band has measured.
constexpr float32 UNMEASURED = -1;
/// Relative slack when a row is split into equal parts, so rounding cannot push the last cell of a part out.
constexpr float64 SPLIT_TOLERANCE = 1e-6;

[[nodiscard]] uint32 CountCells(uint32 extent, uint32 cellExtent) noexcept
{
    return math::Clamp((extent - 1) / cellExtent + 1, uint32{1}, MAX_RENDER_GRAPH_RAY_TILE_GRID_EXTENT);
}
} // namespace

RenderGraphRayTileGrid
MakeCaptureTileGrid(uint32 width, uint32 height, uint32 workgroupWidth, uint32 workgroupHeight) noexcept
{
    const uint32 workgroups = (MIN_CAPTURE_TILE_CELL_PIXELS - 1) / (workgroupWidth * workgroupHeight) + 1;
    return
    {
        .Columns = CountCells(width, workgroupWidth * workgroups),
        .Rows = CountCells(height, workgroupHeight),
    };
}

bool CaptureTilePlan::TryInitialize(const RenderGraphRayTileGrid& grid, uint64 targetNanoseconds) noexcept
{
    mGrid = grid;
    mTargetNanoseconds = static_cast<float64>(math::Max(targetNanoseconds, uint64{1}));
    mLastCellNanoseconds = 0;
    mLastCells = 0;
    mCells.Clear();
    return mCells.TryResize(foundation::usize{grid.Columns} * grid.Rows,
                            Cell{ .AtLeast = 0, .AtMost = UNMEASURED, .BandCells = 0 });
}

CaptureTileTime CaptureTilePlan::predictCell(uint32 cell) const noexcept
{
    const Cell& measured = mCells[cell];
    if (measured.AtMost >= 0)
    {
        return { .AtLeast = static_cast<float64>(measured.AtLeast), .AtMost = static_cast<float64>(measured.AtMost) };
    }
    const float32 above = cell >= mGrid.Columns ? mCells[cell - mGrid.Columns].AtMost : UNMEASURED;
    const float64 nanoseconds = math::Max(mLastCellNanoseconds, static_cast<float64>(above));
    return { .AtLeast = nanoseconds, .AtMost = nanoseconds };
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the first cell, then how many follow.
CaptureTileTime CaptureTilePlan::predictCells(uint32 firstCell, uint32 cells) const noexcept
{
    CaptureTileTime sum;
    for (uint32 cell = 0; cell < cells; ++cell)
    {
        const CaptureTileTime time = predictCell(firstCell + cell);
        sum.AtLeast += time.AtLeast;
        sum.AtMost += time.AtMost;
    }
    return sum;
}

uint32 CaptureTilePlan::ChooseCells(uint32 firstCell) const noexcept
{
    const uint32 cellCount = mGrid.Columns * mGrid.Rows;
    const uint32 rowCells = mGrid.Columns - firstCell % mGrid.Columns;
    uint32 maximum = cellCount - firstCell;
    const CaptureTileTime row = predictCells(firstCell, rowCells);
    if (mCells[firstCell].AtMost < 0)
    {
        const uint32 growth =
            math::Clamp(mLastCells * CAPTURE_TILE_GROWTH, MIN_CAPTURE_TILE_CELLS, MAX_UNMEASURED_CAPTURE_TILE_CELLS);
        maximum = math::Min(maximum, growth);
    }
    else if (const uint32 growth = math::Max(mCells[firstCell].BandCells * CAPTURE_TILE_GROWTH, MIN_CAPTURE_TILE_CELLS);
             growth < rowCells && row.AtMost > mTargetNanoseconds)
    {
        // Nothing shows that the whole row fits the target, so its parts merge step by step.
        maximum = growth;
    }
    const float64 rowNanoseconds = row.AtLeast;
    if (rowCells > maximum || (rowNanoseconds > mTargetNanoseconds && rowCells >= 2 * MIN_CAPTURE_TILE_CELLS))
    {
        // Equal parts rather than full bands and a remainder: every band costs a submission.
        const uint32 mostParts = math::Max(rowCells / MIN_CAPTURE_TILE_CELLS, uint32{1});
        const float64 timeParts = math::Min(rowNanoseconds / mTargetNanoseconds, static_cast<float64>(mostParts));
        uint32 parts = static_cast<uint32>(timeParts);
        parts += static_cast<float64>(parts) < timeParts ? 1 : 0;
        parts = math::Max(parts, (rowCells - 1) / maximum + 1);
        const float64 partNanoseconds = rowNanoseconds / static_cast<float64>(parts) * (1 + SPLIT_TOLERANCE);
        const uint32 limit = math::Min(rowCells, maximum);
        float64 nanoseconds = predictCell(firstCell).AtLeast;
        uint32 cells = 1;
        while (cells < limit)
        {
            nanoseconds += predictCell(firstCell + cells).AtLeast;
            if (nanoseconds > partNanoseconds && cells >= MIN_CAPTURE_TILE_CELLS)
            {
                break;
            }
            ++cells;
        }
        return cells;
    }
    if (rowCells != mGrid.Columns)
    {
        return rowCells;
    }
    // Merge whole rows while they fit or the band is too small; a rectangle cannot end inside a later row.
    uint32 cells = rowCells;
    float64 nanoseconds = row.AtMost;
    while (maximum - cells >= mGrid.Columns)
    {
        nanoseconds += predictCells(firstCell + cells, mGrid.Columns).AtMost;
        if (nanoseconds > mTargetNanoseconds && cells >= MIN_CAPTURE_TILE_CELLS)
        {
            break;
        }
        cells += mGrid.Columns;
    }
    return cells;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the first cell, then how many follow.
void CaptureTilePlan::RecordBand(uint32 firstCell, uint32 cells, const CaptureTileTime& time) noexcept
{
    mLastCells = cells;
    mLastCellNanoseconds = time.AtMost / static_cast<float64>(cells);
    const Cell measured
    {
        .AtLeast = static_cast<float32>(time.AtLeast / static_cast<float64>(cells)),
        .AtMost = static_cast<float32>(mLastCellNanoseconds),
        .BandCells = cells,
    };
    for (uint32 cell = 0; cell < cells; ++cell)
    {
        mCells[firstCell + cell] = measured;
    }
}
} // namespace ludus::graphics::renderer::internal
