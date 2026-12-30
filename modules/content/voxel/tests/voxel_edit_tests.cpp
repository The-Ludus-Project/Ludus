#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_source.h>

#include <ludus/foundation/base/core.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::content::voxel::tests
{
namespace
{
VoxelGrid MakeSeamTestGrid()
{
    // Two chunks along X (32 cells), two along Y (32 cells), one along Z (16 cells) = 4 chunks.
    VoxelGrid grid;
    const VoxelResult parsed = TryParseVoxelSource(R"({
        "format": "ludus.voxel-source",
        "version": 1,
        "cellSizeMetres": 0.5,
        "size": [32, 32, 16],
        "palette": [
            {"baseColor": [180, 170, 160]},
            {"baseColor": [60, 120, 220], "roughness": 0.3},
            {"baseColor": [255, 200, 90], "emission": 20}
        ],
        "boxes": [
            {"minimum": [12, 12, 4], "maximum": [20, 20, 10], "material": 1}
        ]
    })",
                                                   grid);
    REQUIRE(parsed.IsSuccess() == true);
    return grid;
}

void RequireMeshEqual(const VoxelChunkMesh& actual, const VoxelChunkMesh& expected)
{
    REQUIRE(actual.Vertices.GetSize() == expected.Vertices.GetSize());
    for (usize i = 0; i < actual.Vertices.GetSize(); ++i)
    {
        CHECK(actual.Vertices[i].PositionGrid.X == expected.Vertices[i].PositionGrid.X);
        CHECK(actual.Vertices[i].PositionGrid.Y == expected.Vertices[i].PositionGrid.Y);
        CHECK(actual.Vertices[i].PositionGrid.Z == expected.Vertices[i].PositionGrid.Z);
        CHECK(actual.Vertices[i].NormalGrid.X == expected.Vertices[i].NormalGrid.X);
        CHECK(actual.Vertices[i].NormalGrid.Y == expected.Vertices[i].NormalGrid.Y);
        CHECK(actual.Vertices[i].NormalGrid.Z == expected.Vertices[i].NormalGrid.Z);
        CHECK(actual.Vertices[i].Uv.X == expected.Vertices[i].Uv.X);
        CHECK(actual.Vertices[i].Uv.Y == expected.Vertices[i].Uv.Y);
    }
    REQUIRE(actual.Indices.GetSize() == expected.Indices.GetSize());
    for (usize i = 0; i < actual.Indices.GetSize(); ++i)
    {
        CHECK(actual.Indices[i] == expected.Indices[i]);
    }
    REQUIRE(actual.Sections.GetSize() == expected.Sections.GetSize());
    for (usize i = 0; i < actual.Sections.GetSize(); ++i)
    {
        CHECK(actual.Sections[i].Material == expected.Sections[i].Material);
        CHECK(actual.Sections[i].FirstIndex == expected.Sections[i].FirstIndex);
        CHECK(actual.Sections[i].IndexCount == expected.Sections[i].IndexCount);
    }
}

void RequireCacheMatchesCleanCook(const VoxelGrid& grid, const VoxelChunkMeshCache& cache)
{
    const VoxelChunkCoordinate counts = GetVoxelChunkCounts(grid);
    REQUIRE(cache.GetChunkCounts().X == counts.X);
    REQUIRE(cache.GetChunkCounts().Y == counts.Y);
    REQUIRE(cache.GetChunkCounts().Z == counts.Z);
    VoxelChunkMesh fresh;
    for (uint32 z = 0; z < counts.Z; ++z)
    {
        for (uint32 y = 0; y < counts.Y; ++y)
        {
            for (uint32 x = 0; x < counts.X; ++x)
            {
                const VoxelChunkCoordinate chunk{ .X = x, .Y = y, .Z = z };
                REQUIRE(TryBuildVoxelChunkMesh(grid, chunk, fresh).IsSuccess() == true);
                const VoxelChunkMesh* cachedOrNull = cache.GetChunkMeshOrNull(chunk);
                REQUIRE(cachedOrNull != nullptr);
                RequireMeshEqual(*cachedOrNull, fresh);
            }
        }
    }
}
} // namespace

TEST_CASE("Single-cell and box edits across chunk seams match a clean cook and rebuild only touched chunks",
          "[voxel][edit]")
{
    VoxelGrid grid = MakeSeamTestGrid();
    VoxelChunkMeshCache cache;
    usize initialChunks = 0;
    REQUIRE(cache.TryBuild(grid, &initialChunks).IsSuccess() == true);
    CHECK(initialChunks == 4);
    RequireCacheMatchesCleanCook(grid, cache);

    // 1. Add a single interior cell: rebuilds only its owning chunk (1, 0, 0).
    VoxelEditPatch interiorPatch;
    const VoxelEditRequest interiorAdd
    {
        .Operation = VoxelEditOperation::Add,
        .Box = VoxelCellBox::Single(24, 5, 5),
        .Material = 2,
    };
    REQUIRE(TryApplyVoxelEdit(grid, interiorAdd, interiorPatch).IsSuccess() == true);
    interiorPatch.Revision = 1;
    CHECK(interiorPatch.Changes.GetSize() == 1);
    VoxelEditReport report;
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, interiorPatch, report).IsSuccess() == true);
    CHECK(report.Revision == 1);
    CHECK(report.ChangedCellCount == 1);
    CHECK(report.RebuiltChunkCount == 1);
    REQUIRE(report.RebuiltChunks.GetSize() == 1);
    CHECK(report.RebuiltChunks[0].X == 1);
    CHECK(report.RebuiltChunks[0].Y == 0);
    CHECK(report.RebuiltChunks[0].Z == 0);
    RequireCacheMatchesCleanCook(grid, cache);

    // 2. Add a single cell on the X=15 seam: rebuilds (0, 0, 0) and seam neighbor (1, 0, 0).
    VoxelEditPatch seamAddPatch;
    const VoxelEditRequest seamAdd
    {
        .Operation = VoxelEditOperation::Add,
        .Box = VoxelCellBox::Single(15, 2, 5),
        .Material = 3,
    };
    REQUIRE(TryApplyVoxelEdit(grid, seamAdd, seamAddPatch).IsSuccess() == true);
    seamAddPatch.Revision = 2;
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, seamAddPatch, report).IsSuccess() == true);
    CHECK(report.RebuiltChunkCount == 2);
    CHECK(report.RebuiltChunks[0].X == 0);
    CHECK(report.RebuiltChunks[0].Y == 0);
    CHECK(report.RebuiltChunks[1].X == 1);
    CHECK(report.RebuiltChunks[1].Y == 0);
    RequireCacheMatchesCleanCook(grid, cache);

    // 3. Remove a cell at the (X=15, Y=15) corner seam: rebuilds (0,0,0), (1,0,0), (0,1,0) only (not (1,1,0)).
    VoxelEditPatch cornerRemovePatch;
    const VoxelEditRequest cornerRemove
    {
        .Operation = VoxelEditOperation::Remove,
        .Box = VoxelCellBox::Single(15, 15, 5),
    };
    REQUIRE(TryApplyVoxelEdit(grid, cornerRemove, cornerRemovePatch).IsSuccess() == true);
    cornerRemovePatch.Revision = 3;
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, cornerRemovePatch, report).IsSuccess() == true);
    CHECK(report.RebuiltChunkCount == 3);
    CHECK(report.RebuiltChunks[0].X == 0);
    CHECK(report.RebuiltChunks[0].Y == 0);
    CHECK(report.RebuiltChunks[1].X == 1);
    CHECK(report.RebuiltChunks[1].Y == 0);
    CHECK(report.RebuiltChunks[2].X == 0);
    CHECK(report.RebuiltChunks[2].Y == 1);
    RequireCacheMatchesCleanCook(grid, cache);

    // 4. Paint a box spanning across both X and Y chunk seams.
    VoxelEditPatch boxPaintPatch;
    const VoxelEditRequest boxPaint
    {
        .Operation = VoxelEditOperation::Paint,
        .Box = VoxelCellBox{ .Minimum = { .X = 14, .Y = 14, .Z = 4 }, .Maximum = { .X = 17, .Y = 17, .Z = 6 } },
        .Material = 2,
    };
    REQUIRE(TryApplyVoxelEdit(grid, boxPaint, boxPaintPatch).IsSuccess() == true);
    boxPaintPatch.Revision = 4;
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, boxPaintPatch, report).IsSuccess() == true);
    CHECK(report.RebuiltChunkCount == 4);
    RequireCacheMatchesCleanCook(grid, cache);

    // 5. Undo and redo every edit in reverse and forward order; every intermediate state matches a clean cook.
    REQUIRE(TryUndoVoxelEdit(grid, boxPaintPatch).IsSuccess() == true);
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, boxPaintPatch, report).IsSuccess() == true);
    RequireCacheMatchesCleanCook(grid, cache);

    REQUIRE(TryUndoVoxelEdit(grid, cornerRemovePatch).IsSuccess() == true);
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, cornerRemovePatch, report).IsSuccess() == true);
    CHECK(report.RebuiltChunkCount == 3);
    RequireCacheMatchesCleanCook(grid, cache);

    REQUIRE(TryUndoVoxelEdit(grid, seamAddPatch).IsSuccess() == true);
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, seamAddPatch, report).IsSuccess() == true);
    CHECK(report.RebuiltChunkCount == 2);
    RequireCacheMatchesCleanCook(grid, cache);

    REQUIRE(TryUndoVoxelEdit(grid, interiorPatch).IsSuccess() == true);
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, interiorPatch, report).IsSuccess() == true);
    CHECK(report.RebuiltChunkCount == 1);
    RequireCacheMatchesCleanCook(grid, cache);

    // Redo all four.
    REQUIRE(TryRedoVoxelEdit(grid, interiorPatch).IsSuccess() == true);
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, interiorPatch, report).IsSuccess() == true);
    RequireCacheMatchesCleanCook(grid, cache);

    REQUIRE(TryRedoVoxelEdit(grid, seamAddPatch).IsSuccess() == true);
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, seamAddPatch, report).IsSuccess() == true);
    RequireCacheMatchesCleanCook(grid, cache);

    REQUIRE(TryRedoVoxelEdit(grid, cornerRemovePatch).IsSuccess() == true);
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, cornerRemovePatch, report).IsSuccess() == true);
    RequireCacheMatchesCleanCook(grid, cache);

    REQUIRE(TryRedoVoxelEdit(grid, boxPaintPatch).IsSuccess() == true);
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, boxPaintPatch, report).IsSuccess() == true);
    RequireCacheMatchesCleanCook(grid, cache);
}

TEST_CASE("Rejected edits leave the grid and patch unchanged and report cause and fix", "[voxel][edit]")
{
    VoxelGrid grid = MakeSeamTestGrid();
    const VoxelGrid baseline = grid;
    VoxelEditPatch patch;

    const VoxelEditRequest outOfBounds
    {
        .Operation = VoxelEditOperation::Add,
        .Box = VoxelCellBox::Single(32, 0, 0),
        .Material = 1,
    };
    const VoxelResult boundsResult = TryApplyVoxelEdit(grid, outOfBounds, patch);
    CHECK(boundsResult.Status == VoxelStatus::OutOfRange);
    CHECK(DescribeVoxelEditFailure(boundsResult, outOfBounds.Operation).empty() == false);

    const VoxelEditRequest invertedBox
    {
        .Operation = VoxelEditOperation::Add,
        .Box = VoxelCellBox{ .Minimum = { .X = 5, .Y = 0, .Z = 0 }, .Maximum = { .X = 4, .Y = 0, .Z = 0 } },
        .Material = 1,
    };
    const VoxelResult invertedResult = TryApplyVoxelEdit(grid, invertedBox, patch);
    CHECK(invertedResult.Status == VoxelStatus::InvalidArgument);
    CHECK(DescribeVoxelEditFailure(invertedResult, invertedBox.Operation).empty() == false);

    const VoxelEditRequest badMaterial
    {
        .Operation = VoxelEditOperation::Add,
        .Box = VoxelCellBox::Single(0, 0, 0),
        .Material = 9,
    };
    const VoxelResult materialResult = TryApplyVoxelEdit(grid, badMaterial, patch);
    CHECK(materialResult.Status == VoxelStatus::OutOfRange);
    CHECK(DescribeVoxelEditFailure(materialResult, badMaterial.Operation).empty() == false);

    const VoxelEditRequest occupiedAdd
    {
        .Operation = VoxelEditOperation::Add,
        .Box = VoxelCellBox::Single(14, 14, 5),
        .Material = 2,
    };
    const VoxelResult occupiedResult = TryApplyVoxelEdit(grid, occupiedAdd, patch);
    CHECK(occupiedResult.Status == VoxelStatus::DuplicateEntry);
    CHECK(DescribeVoxelEditFailure(occupiedResult, occupiedAdd.Operation).empty() == false);

    const VoxelEditRequest emptyRemove
    {
        .Operation = VoxelEditOperation::Remove,
        .Box = VoxelCellBox::Single(0, 0, 0),
    };
    const VoxelResult emptyRemoveResult = TryApplyVoxelEdit(grid, emptyRemove, patch);
    CHECK(emptyRemoveResult.Status == VoxelStatus::MissingField);
    CHECK(DescribeVoxelEditFailure(emptyRemoveResult, emptyRemove.Operation).empty() == false);

    const VoxelEditRequest samePaint
    {
        .Operation = VoxelEditOperation::Paint,
        .Box = VoxelCellBox::Single(14, 14, 5),
        .Material = 1,
    };
    const VoxelResult samePaintResult = TryApplyVoxelEdit(grid, samePaint, patch);
    CHECK(samePaintResult.Status == VoxelStatus::DuplicateEntry);
    CHECK(DescribeVoxelEditFailure(samePaintResult, samePaint.Operation).empty() == false);

    CHECK(patch.Changes.IsEmpty() == true);
    for (usize i = 0; i < grid.Cells.GetSize(); ++i)
    {
        REQUIRE(grid.Cells[i] == baseline.Cells[i]);
    }
}

TEST_CASE("An edit checks the cells it reads and leaves the others to the whole-grid check", "[voxel][edit]")
{
    VoxelGrid grid = MakeSeamTestGrid();
    VoxelChunkMeshCache cache;
    REQUIRE(cache.TryBuild(grid).IsSuccess() == true);
    constexpr uint16 OUTSIDE_PALETTE = 9;
    // The damaged cell is in chunk (0, 0, 0). The edits below touch chunk (1, 1, 0), and then the damaged one.
    const usize damaged = GetVoxelCellIndex(grid, 2, 3, 4);
    grid.Cells[damaged] = OUTSIDE_PALETTE;
    REQUIRE(ValidateVoxelGrid(grid).Status == VoxelStatus::OutOfRange);
    CHECK(cache.TryBuild(grid).Status == VoxelStatus::OutOfRange);

    VoxelEditPatch patch;
    const VoxelEditRequest far
    {
        .Operation = VoxelEditOperation::Add,
        .Box = VoxelCellBox::Single(28, 28, 8),
        .Material = 2,
    };
    REQUIRE(TryApplyVoxelEdit(grid, far, patch).IsSuccess() == true);
    VoxelEditReport report;
    REQUIRE(cache.TryApplyPatchAndUpdate(grid, patch, report).IsSuccess() == true);
    CHECK(report.RebuiltChunkCount == 1);
    REQUIRE(TryUndoVoxelEdit(grid, patch).IsSuccess() == true);

    const auto requireDamage = [&](const VoxelResult& result) {
        CHECK(result.Status == VoxelStatus::OutOfRange);
        CHECK(result.Field == "cells");
        CHECK(result.Index == damaged);
    };
    const VoxelEditRequest across
    {
        .Operation = VoxelEditOperation::Add,
        .Box = { .Minimum = { .X = 0, .Y = 3, .Z = 4 }, .Maximum = { .X = 3, .Y = 3, .Z = 4 } },
        .Material = 2,
    };
    VoxelEditPatch refused;
    requireDamage(TryApplyVoxelEdit(grid, across, refused));
    CHECK(refused.Changes.IsEmpty() == true);
    CHECK(GetVoxelCell(grid, 0, 3, 4) == voxel_format::EMPTY_CELL);
    const VoxelChunkCoordinate chunks[]{{ .X = 0 }};
    VoxelChunkMeshUpdate update;
    requireDamage(cache.TryPrepareUpdate(grid, chunks, update));
    VoxelCellInspection inspection;
    requireDamage(InspectVoxelCell(grid, { .X = 2, .Y = 3, .Z = 4 }, inspection));
    CHECK(InspectVoxelCell(grid, { .X = 1, .Y = 3, .Z = 4 }, inspection).IsSuccess() == true);
}

TEST_CASE("Voxel inspection reports exact cell, block, chunk and material", "[voxel][edit]")
{
    const VoxelGrid grid = MakeSeamTestGrid();
    VoxelCellInspection occupied;
    REQUIRE(InspectVoxelCell(grid, { .X = 17, .Y = 19, .Z = 5 }, occupied).IsSuccess() == true);
    CHECK(occupied.IsOccupied == true);
    CHECK(occupied.Cell.X == 17);
    CHECK(occupied.Cell.Y == 19);
    CHECK(occupied.Cell.Z == 5);
    CHECK(occupied.Block.X == 4);
    CHECK(occupied.Block.Y == 4);
    CHECK(occupied.Block.Z == 1);
    CHECK(occupied.Chunk.X == 1);
    CHECK(occupied.Chunk.Y == 1);
    CHECK(occupied.Chunk.Z == 0);
    CHECK(occupied.Material == 1);
    CHECK(occupied.MaterialValues.Red == 180);
    CHECK(occupied.HasDirectionalBounds == false);

    VoxelCellInspection empty;
    REQUIRE(InspectVoxelCell(grid, { .X = 1, .Y = 2, .Z = 3 }, empty).IsSuccess() == true);
    CHECK(empty.IsOccupied == false);
    CHECK(empty.Material == 0);
    CHECK(empty.Block.X == 0);
    CHECK(empty.Chunk.X == 0);

    VoxelCellInspection outOfRange = occupied;
    CHECK(InspectVoxelCell(grid, { .X = 32, .Y = 0, .Z = 0 }, outOfRange).Status == VoxelStatus::OutOfRange);
    CHECK(outOfRange.Cell.X == 17);
}

TEST_CASE("A prepared chunk update stays apart from the cache until it is committed", "[voxel][edit]")
{
    VoxelGrid grid = MakeSeamTestGrid();
    VoxelChunkMeshCache cache;
    REQUIRE(cache.TryBuild(grid).IsSuccess() == true);
    VoxelGrid before = MakeSeamTestGrid();

    VoxelEditPatch patch;
    const VoxelEditRequest add
    {
        .Operation = VoxelEditOperation::Add,
        .Box = VoxelCellBox::Single(15, 2, 5),
        .Material = 3,
    };
    REQUIRE(TryApplyVoxelEdit(grid, add, patch).IsSuccess() == true);
    const VoxelChunkCoordinate touched[]{{ .X = 0 }, { .X = 1 }};
    VoxelChunkMeshUpdate update;
    REQUIRE(cache.TryPrepareUpdate(grid, touched, update).IsSuccess() == true);
    REQUIRE(update.Chunks.GetSize() == 2);
    REQUIRE(update.Meshes.GetSize() == 2);
    RequireCacheMatchesCleanCook(before, cache);

    // A failed preparation keeps the update that was ready.
    const VoxelChunkCoordinate outside[]{{ .X = 2 }};
    CHECK(cache.TryPrepareUpdate(grid, outside, update).IsSuccess() == false);
    REQUIRE(update.Chunks.GetSize() == 2);

    cache.CommitUpdate(update);
    RequireCacheMatchesCleanCook(grid, cache);
}

TEST_CASE("Stale chunk rebuilds cannot publish over newer revisions", "[voxel][edit]")
{
    VoxelMeshRevisionState state;
    state.Reset(1);
    CHECK(state.GetPublishedRevision() == 1);
    CHECK(state.HasPendingRevision() == false);

    const uint64 second = state.RequestNext();
    const uint64 third = state.RequestNext();
    CHECK(second == 2);
    CHECK(third == 3);
    CHECK(state.HasPendingRevision() == true);
    CHECK(state.TryPublish(second) == false);
    CHECK(state.GetPublishedRevision() == 1);
    CHECK(state.TryPublish(third) == true);
    CHECK(state.GetPublishedRevision() == 3);
    CHECK(state.HasPendingRevision() == false);
    CHECK(state.TryPublish(second) == false);
    CHECK(state.TryPublish(third) == false);
    CHECK(state.GetPublishedRevision() == 3);
}
} // namespace ludus::content::voxel::tests
