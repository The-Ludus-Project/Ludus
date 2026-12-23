#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

namespace ludus::graphics::renderer::internal
{
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;

/// Smallest pixel area of one capture grid cell: a full 64 x 1 or 8 x 8 workgroup.
inline constexpr uint32 MIN_CAPTURE_TILE_CELL_PIXELS = 64;
/// Fewest cells of a band, unless the rest of its row or image is shorter: 512 pixels. Splitting further did not
/// shorten the observed time: in the band-size sweep of docs/architecture/render-graph-frame-capture.md, "Column
/// tiles for costly rows", the median band took 12 ms at every size from 64 to 960 pixels. The floor also bounds the
/// layout when every band waits behind other GPU work, which no split shortens.
inline constexpr uint32 MIN_CAPTURE_TILE_CELLS = 8;
/// Most cells of a band over cells no sample has measured: 2048 pixels, about one row of a full-HD image. It bounds
/// the time of a band that runs from a cheap part of the image, such as a sky, into a costly one.
inline constexpr uint32 MAX_UNMEASURED_CAPTURE_TILE_CELLS = 32;
/// A band over unmeasured cells holds at most this many times the cells of the band before it, and a part of a row at
/// most this many times the cells of the part there in the sample before.
inline constexpr uint32 CAPTURE_TILE_GROWTH = 2;

/// Cells over a width x height image that fill whole workgroups of the ray kernel, so a band narrower than the
/// image leaves no threads idle.
/// @pre Every extent is at least one.
[[nodiscard]] RenderGraphRayTileGrid
MakeCaptureTileGrid(uint32 width, uint32 height, uint32 workgroupWidth, uint32 workgroupHeight) noexcept;

/// Bounds on the time one band or cell took, in nanoseconds. A capture only learns that a band has completed when it
/// next looks, so the time lies between the last look that found the band running and the first that found it done.
struct CaptureTileTime final
{
    float64 AtLeast = 0;
    float64 AtMost = 0;
};

/// Sizes a frame capture's bands (RenderGraph::SetRayTileCells) so each takes about a target time. It keeps the
/// measured time of every grid cell. The first sample explores with short bands sized from the band before and the
/// row above; later samples pack measured cells: a costly grid row is split into column tiles of equal predicted
/// time, cheap rows are merged.
/// A row is split when it took at least the target, and rows are merged when together they took at most the target.
/// Between the two a row stays one band. Splitting on the later bound would never end: a part observed at the same
/// look as its whole row seems to cost as much, so a row split once, for example behind other GPU work, would stay
/// split and pay for the added submissions in every sample.
/// A part that finished before the first look proves nothing about its row's least time, so unless the row's upper
/// bound fits the target, its parts at most double from one sample to the next rather than merging back into one band
/// at once. Each band's time replaces its cells' previous one, so such a row is measured again in the next sample.
class CaptureTilePlan final
{
public:
    /// Forget every measurement and cover a new grid.
    /// @param targetNanoseconds Time each band should take; zero is read as one.
    /// @return False when the cell times cannot be allocated; the plan is then unusable.
    [[nodiscard]] bool TryInitialize(const RenderGraphRayTileGrid& grid, uint64 targetNanoseconds) noexcept;
    /// Cells of the band that starts at firstCell: part of one grid row, or whole rows from a row's start.
    /// @pre TryInitialize succeeded and firstCell is inside the grid.
    [[nodiscard]] uint32 ChooseCells(uint32 firstCell) const noexcept;
    /// Charge a completed band's time evenly to its cells.
    /// @param leastNanoseconds Time after which the band was last seen running; zero when it never was.
    /// @param mostNanoseconds Time after which the band was first seen complete.
    /// @pre The band is inside the grid and holds at least one cell, and leastNanoseconds <= mostNanoseconds.
    void RecordBand(uint32 firstCell, uint32 cells, uint64 leastNanoseconds, uint64 mostNanoseconds) noexcept;

private:
    struct Cell final
    {
        float32 AtLeast = 0;
        float32 AtMost = 0;
        /// Cells of the latest band that covered this one.
        uint32 BandCells = 0;
    };
    /// Expected time of a cell: measured in an earlier sample, or the larger upper bound of the last band's rate and
    /// the cell above, so that a first sample errs toward short bands.
    [[nodiscard]] CaptureTileTime predictCell(uint32 cell) const noexcept;
    /// Expected time of consecutive cells.
    [[nodiscard]] CaptureTileTime predictCells(uint32 firstCell, uint32 cells) const noexcept;

    RenderGraphRayTileGrid mGrid{};
    float64 mTargetNanoseconds = 1;
    /// Nanoseconds of each cell in its latest band; AtMost is negative until measured.
    foundation::Array<Cell> mCells;
    /// Nanoseconds per cell until the latest band was first seen complete.
    float64 mLastCellNanoseconds = 0;
    /// Cells of the latest band; zero before the first.
    uint32 mLastCells = 0;
};
} // namespace ludus::graphics::renderer::internal
