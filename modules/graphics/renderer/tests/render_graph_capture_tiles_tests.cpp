#include "../src/internal/gpu_preview_data.h"
#include "../src/internal/render_graph_capture_tiles.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace internal = ludus::graphics::renderer::internal;

namespace
{
constexpr uint32 FULL_HD_WIDTH = 1920;
constexpr uint32 FULL_HD_HEIGHT = 1080;
/// Workgroup of a ray kernel without an authored size.
constexpr uint32 ROW_WORKGROUP = 64;
constexpr uint64 NANOSECONDS_PER_MILLISECOND = 1'000'000;
/// Band target of the Editor's viewport graph capture.
constexpr uint64 TARGET_NANOSECONDS = 33 * NANOSECONDS_PER_MILLISECOND;

/// One simulated sample.
struct Sample final
{
    uint32 Bands = 0;
    uint64 LongestNanoseconds = 0;
    uint32 MostCells = 0;
};

/// Run one sample of a plan over cells of known cost, each band also waiting a fixed time, checking that the bands are
/// rectangles that cover the grid. The plan learns of a completion at the next multiple of lookNanoseconds after the
/// band starts, or at once when that is zero. The sample's longest band is the time the band really took.
Sample RunSample(internal::CaptureTilePlan& inoutPlan,
                 const renderer::RenderGraphRayTileGrid& grid,
                 const Array<uint64>& cellNanoseconds,
                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the cost of a band, then how it is seen.
                 uint64 waitNanoseconds = 0,
                 uint64 lookNanoseconds = 0)
{
    Sample sample;
    uint32 cell = 0;
    uint32 covered = 0;
    do
    {
        const uint32 cells = inoutPlan.ChooseCells(cell);
        const internal::GpuPreviewTileRegion region =
            internal::MakeGpuPreviewTileRegion(grid.Columns, grid.Rows, cell, cells);
        // The graph dispatches exactly the cells the plan chose, so their time is charged to the right cells.
        REQUIRE((region.ColumnEnd - region.ColumnOrigin) * (region.RowEnd - region.RowOrigin) == cells);
        uint64 nanoseconds = waitNanoseconds;
        for (uint32 i = 0; i < cells; ++i)
        {
            nanoseconds += cellNanoseconds[cell + i];
        }
        uint64 leastNanoseconds = nanoseconds;
        uint64 mostNanoseconds = nanoseconds;
        if (lookNanoseconds != 0)
        {
            leastNanoseconds = (nanoseconds - 1) / lookNanoseconds * lookNanoseconds;
            mostNanoseconds = leastNanoseconds + lookNanoseconds;
        }
        inoutPlan.RecordBand(cell,
                             cells,
                             {
                                 .AtLeast = static_cast<float64>(leastNanoseconds),
                                 .AtMost = static_cast<float64>(mostNanoseconds),
                             });
        ++sample.Bands;
        sample.LongestNanoseconds = math::Max(sample.LongestNanoseconds, nanoseconds);
        sample.MostCells = math::Max(sample.MostCells, cells);
        covered += cells;
        cell = internal::GetNextGpuPreviewTileCell(region);
    } while (cell != 0);
    REQUIRE(covered == grid.Columns * grid.Rows);
    return sample;
}
} // namespace

TEST_CASE("Capture grid cells hold whole workgroups of at least 64 pixels", "[render-graph][render-graph-tiles]")
{
    constexpr uint32 SQUARE_WORKGROUP = 8;
    const renderer::RenderGraphRayTileGrid rows =
        internal::MakeCaptureTileGrid(FULL_HD_WIDTH, FULL_HD_HEIGHT, ROW_WORKGROUP, 1);
    CHECK(rows.Columns == FULL_HD_WIDTH / ROW_WORKGROUP);
    CHECK(rows.Rows == FULL_HD_HEIGHT);
    const renderer::RenderGraphRayTileGrid squares =
        internal::MakeCaptureTileGrid(FULL_HD_WIDTH, FULL_HD_HEIGHT, SQUARE_WORKGROUP, SQUARE_WORKGROUP);
    CHECK(squares.Columns == FULL_HD_WIDTH / SQUARE_WORKGROUP);
    CHECK(squares.Rows == FULL_HD_HEIGHT / SQUARE_WORKGROUP);
    // A one-pixel workgroup still gets 64-pixel cells, and a partial cell covers the remainder.
    const renderer::RenderGraphRayTileGrid single = internal::MakeCaptureTileGrid(ROW_WORKGROUP + 1, 1, 1, 1);
    CHECK(single.Columns == 2);
    CHECK(single.Rows == 1);
    CHECK(internal::MakeCaptureTileGrid(1, ~uint32{0}, 1, 1).Rows == renderer::MAX_RENDER_GRAPH_RAY_TILE_GRID_EXTENT);
}

TEST_CASE("Tile regions of any band sizes cover every pixel of every pass exactly once",
          "[render-graph][render-graph-tiles]")
{
    // An image the grid does not divide, one pass at half its extent, and one smaller than the grid.
    constexpr uint32 COLUMNS = 5;
    constexpr uint32 ROWS = 7;
    constexpr uint32 WIDTH = 37;
    constexpr uint32 HEIGHT = 23;
    constexpr StaticArray<StaticArray<uint32, 2>, 3> EXTENTS{{{{WIDTH, HEIGHT}}, {{WIDTH / 2, HEIGHT / 2}}, {{3, 2}}}};
    constexpr StaticArray<uint32, 5> BAND_CELLS{{1, 3, 12, 4, 100}};
    for (const StaticArray<uint32, 2>& extent : EXTENTS)
    {
        Array<uint32> visits;
        REQUIRE(visits.TryResize(usize{extent[0]} * extent[1], 0) == true);
        uint32 cell = 0;
        usize band = 0;
        do
        {
            const internal::GpuPreviewTileRegion region =
                internal::MakeGpuPreviewTileRegion(COLUMNS, ROWS, cell, BAND_CELLS[band++ % BAND_CELLS.GetSize()]);
            internal::GpuPreviewUniform uniform{};
            uniform.Dimensions[0] = extent[0];
            uniform.Dimensions[1] = extent[1];
            internal::SetGpuPreviewTile(uniform, region);
            for (uint32 y = uniform.Tile[internal::GPU_PREVIEW_TILE_ORIGIN_Y];
                 y < uniform.Tile[internal::GPU_PREVIEW_TILE_END_Y];
                 ++y)
            {
                for (uint32 x = uniform.Tile[internal::GPU_PREVIEW_TILE_ORIGIN_X];
                     x < uniform.Tile[internal::GPU_PREVIEW_TILE_END_X];
                     ++x)
                {
                    ++visits[usize{y} * extent[0] + x];
                }
            }
            cell = internal::GetNextGpuPreviewTileCell(region);
        } while (cell != 0);
        CAPTURE(extent[0], extent[1]);
        usize wrong = 0;
        for (const uint32 count : visits)
        {
            wrong += count == 1 ? 0 : 1;
        }
        CHECK(wrong == 0);
    }
    CHECK(internal::GpuPreviewTileRegion{}.IsWhole() == true);
    CHECK(internal::MakeGpuPreviewTileRegion(COLUMNS, ROWS, 0, COLUMNS * ROWS).IsWhole() == true);
    CHECK(internal::MakeGpuPreviewTileRegion(COLUMNS, ROWS, 0, COLUMNS * ROWS - 1).IsWhole() == false);
}

TEST_CASE("A capture splits rows costlier than the band target into column tiles", "[render-graph][render-graph-tiles]")
{
    // The #3214 stress scene: rows of 1920 pixels that take 20 to 57 ms against a 33 ms target.
    constexpr uint64 CHEAP_ROW_NANOSECONDS = 20 * NANOSECONDS_PER_MILLISECOND;
    constexpr uint64 COSTLY_ROW_NANOSECONDS = 57 * NANOSECONDS_PER_MILLISECOND;
    const renderer::RenderGraphRayTileGrid grid =
        internal::MakeCaptureTileGrid(FULL_HD_WIDTH, FULL_HD_HEIGHT, ROW_WORKGROUP, 1);
    Array<uint64> costs;
    REQUIRE(costs.TryResize(usize{grid.Columns} * grid.Rows, 0) == true);
    for (uint32 row = 0; row < grid.Rows; ++row)
    {
        const uint64 rowNanoseconds =
            CHEAP_ROW_NANOSECONDS + (COSTLY_ROW_NANOSECONDS - CHEAP_ROW_NANOSECONDS) * row / (grid.Rows - 1);
        for (uint32 column = 0; column < grid.Columns; ++column)
        {
            costs[usize{row} * grid.Columns + column] = rowNanoseconds / grid.Columns;
        }
    }
    internal::CaptureTilePlan plan;
    REQUIRE(plan.TryInitialize(grid, TARGET_NANOSECONDS) == true);
    // Within the first sample too: the interval a splitter drag sees is a band of the sample in flight.
    constexpr uint64 TOLERANCE_NANOSECONDS = NANOSECONDS_PER_MILLISECOND;
    const Sample first = RunSample(plan, grid, costs);
    CHECK(first.LongestNanoseconds <= TARGET_NANOSECONDS + TOLERANCE_NANOSECONDS);
    CHECK(first.MostCells <= internal::MAX_UNMEASURED_CAPTURE_TILE_CELLS);
    const Sample second = RunSample(plan, grid, costs);
    CHECK(second.LongestNanoseconds <= TARGET_NANOSECONDS + TOLERANCE_NANOSECONDS);
    // At most two tiles per costly row, so no row pays for more submissions than it needs.
    CHECK(second.Bands <= 2 * grid.Rows);
    CHECK(second.Bands >= grid.Rows);
}

TEST_CASE("A capture bounds the first band that runs from a cheap region into a costly one",
          "[render-graph][render-graph-tiles]")
{
    // A free sky above ground a thousand times costlier: the last sky band's rate says nothing about the ground.
    constexpr uint64 SKY_NANOSECONDS = 1000;
    constexpr uint64 GROUND_NANOSECONDS = NANOSECONDS_PER_MILLISECOND;
    const renderer::RenderGraphRayTileGrid grid =
        internal::MakeCaptureTileGrid(FULL_HD_WIDTH, FULL_HD_HEIGHT, ROW_WORKGROUP, 1);
    Array<uint64> costs;
    REQUIRE(costs.TryResize(usize{grid.Columns} * grid.Rows, SKY_NANOSECONDS) == true);
    for (usize cell = costs.GetSize() / 2; cell < costs.GetSize(); ++cell)
    {
        costs[cell] = GROUND_NANOSECONDS;
    }
    internal::CaptureTilePlan plan;
    REQUIRE(plan.TryInitialize(grid, TARGET_NANOSECONDS) == true);
    const Sample first = RunSample(plan, grid, costs);
    CHECK(first.LongestNanoseconds <= internal::MAX_UNMEASURED_CAPTURE_TILE_CELLS * GROUND_NANOSECONDS);
    // Measured, the sky merges into one band and the ground keeps to the target.
    const Sample second = RunSample(plan, grid, costs);
    CHECK(second.LongestNanoseconds <= TARGET_NANOSECONDS);
    CHECK(second.Bands <= grid.Rows / 2 + 2);
}

TEST_CASE("Waits behind other GPU work do not split capture bands without end", "[render-graph][render-graph-tiles]")
{
    // Every band waits longer than the target, for example behind another application's frames. No split can meet
    // the target, so the layout must settle instead of falling to one cell per band.
    constexpr uint64 WAIT_NANOSECONDS = 40 * NANOSECONDS_PER_MILLISECOND;
    constexpr uint64 CELL_NANOSECONDS = NANOSECONDS_PER_MILLISECOND / 2;
    constexpr uint32 SAMPLES = 8;
    const renderer::RenderGraphRayTileGrid grid =
        internal::MakeCaptureTileGrid(FULL_HD_WIDTH, FULL_HD_HEIGHT, ROW_WORKGROUP, 1);
    Array<uint64> costs;
    REQUIRE(costs.TryResize(usize{grid.Columns} * grid.Rows, CELL_NANOSECONDS) == true);
    internal::CaptureTilePlan plan;
    REQUIRE(plan.TryInitialize(grid, TARGET_NANOSECONDS) == true);
    // Rows split no further than bands of 512 pixels.
    const uint32 mostBands = grid.Rows * (grid.Columns / internal::MIN_CAPTURE_TILE_CELLS);
    for (uint32 sample = 0; sample < SAMPLES; ++sample)
    {
        CHECK(RunSample(plan, grid, costs, WAIT_NANOSECONDS).Bands <= mostBands + grid.Rows);
    }
    // Once the waits end, the bands grow back to the target.
    static_cast<void>(RunSample(plan, grid, costs));
    static_cast<void>(RunSample(plan, grid, costs));
    const Sample recovered = RunSample(plan, grid, costs);
    CHECK(recovered.Bands <= grid.Rows);
    CHECK(recovered.LongestNanoseconds <= TARGET_NANOSECONDS);
}

TEST_CASE("Rows split behind other GPU work merge again when completion is seen late",
          "[render-graph][render-graph-tiles]")
{
    // An Editor looks at the band in flight every 12 ms or so. A 28 ms row is then seen complete after 36 ms, and each
    // of its halves after 24 ms: judged by those times, a row split once never fits the 33 ms target again.
    constexpr uint64 LOOK_NANOSECONDS = 12 * NANOSECONDS_PER_MILLISECOND;
    constexpr uint64 WAIT_NANOSECONDS = 100 * NANOSECONDS_PER_MILLISECOND;
    constexpr uint64 ROW_NANOSECONDS = 28 * NANOSECONDS_PER_MILLISECOND;
    constexpr uint64 COSTLY_ROW_NANOSECONDS = 57 * NANOSECONDS_PER_MILLISECOND;
    const renderer::RenderGraphRayTileGrid grid =
        internal::MakeCaptureTileGrid(FULL_HD_WIDTH, FULL_HD_HEIGHT, ROW_WORKGROUP, 1);
    const uint32 costlyRows = grid.Rows / 2;
    Array<uint64> costs;
    REQUIRE(costs.TryResize(usize{grid.Columns} * grid.Rows, ROW_NANOSECONDS / grid.Columns) == true);
    for (uint32 cell = 0; cell < costlyRows * grid.Columns; ++cell)
    {
        costs[cell] = COSTLY_ROW_NANOSECONDS / grid.Columns;
    }
    internal::CaptureTilePlan plan;
    REQUIRE(plan.TryInitialize(grid, TARGET_NANOSECONDS) == true);
    CHECK(RunSample(plan, grid, costs, WAIT_NANOSECONDS, LOOK_NANOSECONDS).Bands > 2 * grid.Rows);
    // Parts at most double from sample to sample, so a row split into four parts needs two samples to become one.
    static_cast<void>(RunSample(plan, grid, costs, 0, LOOK_NANOSECONDS));
    static_cast<void>(RunSample(plan, grid, costs, 0, LOOK_NANOSECONDS));
    const Sample recovered = RunSample(plan, grid, costs, 0, LOOK_NANOSECONDS);
    // One band per ordinary row, two per costly one, and no band past the target by more than one look.
    CHECK(recovered.Bands == grid.Rows + costlyRows);
    CHECK(recovered.LongestNanoseconds <= TARGET_NANOSECONDS + LOOK_NANOSECONDS);
}

TEST_CASE("Costly rows stay split when every part finishes between two looks", "[render-graph][render-graph-tiles]")
{
    // A 100 ms row against looks every 40 ms: a part within the target is never seen running, so its time has no lower
    // bound. Taken alone, that would merge the whole row again in every other sample.
    constexpr uint64 LOOK_NANOSECONDS = 40 * NANOSECONDS_PER_MILLISECOND;
    constexpr uint64 ROW_NANOSECONDS = 100 * NANOSECONDS_PER_MILLISECOND;
    constexpr uint64 TOLERANCE_NANOSECONDS = NANOSECONDS_PER_MILLISECOND;
    constexpr uint32 SAMPLES = 8;
    const renderer::RenderGraphRayTileGrid grid =
        internal::MakeCaptureTileGrid(FULL_HD_WIDTH, FULL_HD_HEIGHT, ROW_WORKGROUP, 1);
    Array<uint64> costs;
    REQUIRE(costs.TryResize(usize{grid.Columns} * grid.Rows, ROW_NANOSECONDS / grid.Columns) == true);
    internal::CaptureTilePlan plan;
    REQUIRE(plan.TryInitialize(grid, TARGET_NANOSECONDS) == true);
    for (uint32 sample = 0; sample < SAMPLES; ++sample)
    {
        CAPTURE(sample);
        CHECK(RunSample(plan, grid, costs, 0, LOOK_NANOSECONDS).LongestNanoseconds <=
              2 * TARGET_NANOSECONDS + TOLERANCE_NANOSECONDS);
    }
}

TEST_CASE("Capture bands collapse to one for a cheap sample and stop at 512 pixels for a costly one",
          "[render-graph][render-graph-tiles]")
{
    constexpr renderer::RenderGraphRayTileGrid GRID{ .Columns = 3, .Rows = 40 };
    constexpr uint32 CELLS = GRID.Columns * GRID.Rows;
    Array<uint64> costs;
    REQUIRE(costs.TryResize(CELLS, 1) == true);
    internal::CaptureTilePlan plan;
    REQUIRE(plan.TryInitialize(GRID, TARGET_NANOSECONDS) == true);
    CHECK(RunSample(plan, GRID, costs).Bands > 1);
    CHECK(RunSample(plan, GRID, costs).Bands == 1);
    for (uint64& cost : costs)
    {
        cost = TARGET_NANOSECONDS * 2;
    }
    // One oversized band teaches the plan the new cost.
    CHECK(RunSample(plan, GRID, costs).Bands == 1);
    // Bands of three narrow rows reach eight cells, the smallest band.
    constexpr uint32 LEAST_ROWS = (internal::MIN_CAPTURE_TILE_CELLS - 1) / GRID.Columns + 1;
    CHECK(RunSample(plan, GRID, costs).Bands == (GRID.Rows - 1) / LEAST_ROWS + 1);
    // A zero target is read as one nanosecond, and an unbounded time neither overflows nor stalls.
    REQUIRE(plan.TryInitialize(GRID, 0) == true);
    constexpr float64 LONGEST_NANOSECONDS = static_cast<float64>(~uint64{0});
    plan.RecordBand(0, 1, { .AtLeast = LONGEST_NANOSECONDS, .AtMost = LONGEST_NANOSECONDS });
    CHECK(plan.ChooseCells(0) == LEAST_ROWS * GRID.Columns);
    CHECK(plan.ChooseCells(1) == GRID.Columns - 1);
}
