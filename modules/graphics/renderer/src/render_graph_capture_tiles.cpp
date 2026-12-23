#include "internal/render_graph_capture_tiles.h"

#include <ludus/foundation/math/scalar.hpp>

// Design and measurements: docs/architecture/render-graph-frame-capture.md, "Column tiles for costly rows".
namespace ludus::graphics::renderer::internal
{
namespace
{
namespace math = foundation::math;
/// Marks a cell no band has measured.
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
    mCellNanoseconds.Clear();
    return mCellNanoseconds.TryResize(foundation::usize{grid.Columns} * grid.Rows, UNMEASURED);
}

float64 CaptureTilePlan::predictCell(uint32 cell) const noexcept
{
    const float32 measured = mCellNanoseconds[cell];
    if (measured >= 0)
    {
        return static_cast<float64>(measured);
    }
    const float32 above = cell >= mGrid.Columns ? mCellNanoseconds[cell - mGrid.Columns] : UNMEASURED;
    return math::Max(mLastCellNanoseconds, static_cast<float64>(above));
}

uint32 CaptureTilePlan::ChooseCells(uint32 firstCell) const noexcept
{
    const uint32 cellCount = mGrid.Columns * mGrid.Rows;
    const uint32 rowCells = mGrid.Columns - firstCell % mGrid.Columns;
    uint32 maximum = cellCount - firstCell;
    if (mCellNanoseconds[firstCell] < 0)
    {
        const uint32 growth =
            math::Clamp(mLastCells * CAPTURE_TILE_GROWTH, MIN_CAPTURE_TILE_CELLS, MAX_UNMEASURED_CAPTURE_TILE_CELLS);
        maximum = math::Min(maximum, growth);
    }
    float64 rowNanoseconds = 0;
    for (uint32 cell = 0; cell < rowCells; ++cell)
    {
        rowNanoseconds += predictCell(firstCell + cell);
    }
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
        float64 nanoseconds = predictCell(firstCell);
        uint32 cells = 1;
        while (cells < limit)
        {
            nanoseconds += predictCell(firstCell + cells);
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
    float64 nanoseconds = rowNanoseconds;
    while (maximum - cells >= mGrid.Columns)
    {
        for (uint32 cell = 0; cell < mGrid.Columns; ++cell)
        {
            nanoseconds += predictCell(firstCell + cells + cell);
        }
        if (nanoseconds > mTargetNanoseconds && cells >= MIN_CAPTURE_TILE_CELLS)
        {
            break;
        }
        cells += mGrid.Columns;
    }
    return cells;
}

void CaptureTilePlan::RecordBand(uint32 firstCell, uint32 cells, uint64 nanoseconds) noexcept
{
    mLastCells = cells;
    mLastCellNanoseconds = static_cast<float64>(nanoseconds) / static_cast<float64>(cells);
    for (uint32 cell = 0; cell < cells; ++cell)
    {
        mCellNanoseconds[firstCell + cell] = static_cast<float32>(mLastCellNanoseconds);
    }
}
} // namespace ludus::graphics::renderer::internal
