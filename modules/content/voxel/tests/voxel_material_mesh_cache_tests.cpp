#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_material_mesh_cache.h>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <voxel_face_lists.h>

namespace ludus::content::voxel::tests
{
namespace
{
using foundation::Array;

constexpr uint32 CHUNK_EDGE = voxel_format::CHUNK_EDGE_CELLS;
/// Three chunks along X and Z and two along Y, the last ones partly outside the grid.
constexpr uint32 SIZE_X = 40;
constexpr uint32 SIZE_Y = 24;
constexpr uint32 SIZE_Z = 40;
constexpr uint32 GROUND_CELLS = 15;
constexpr uint16 GROUND = 1;
constexpr uint16 GRASS = 2;
constexpr uint16 SPARE = 4; ///< In the palette, but no cell uses it at the start.

/// Ground of two materials whose surface lies one cell below a chunk seam.
VoxelGrid MakeGround()
{
    VoxelGrid grid;
    grid.SizeX = SIZE_X;
    grid.SizeY = SIZE_Y;
    grid.SizeZ = SIZE_Z;
    grid.CellSizeMicrometres = voxel_format::CELL_SIZE_UNITS_PER_METRE / 4;
    REQUIRE(grid.Palette.TryResize(SPARE) == true);
    REQUIRE(grid.Cells.TryResize(usize{SIZE_X} * SIZE_Y * SIZE_Z) == true);
    for (uint32 z = 0; z < SIZE_Z; ++z)
    {
        for (uint32 y = 0; y < GROUND_CELLS; ++y)
        {
            for (uint32 x = 0; x < SIZE_X; ++x)
            {
                grid.Cells[GetVoxelCellIndex(grid, x, y, z)] = y + 1 == GROUND_CELLS ? GRASS : GROUND;
            }
        }
    }
    return grid;
}

/// Cells, chunk meshes and draw meshes that are edited together.
struct EditedGrid final
{
    VoxelGrid Grid = MakeGround();
    VoxelChunkMeshCache Chunks;
    VoxelMaterialMeshCache Meshes;

    EditedGrid()
    {
        REQUIRE(Chunks.TryBuild(Grid).IsSuccess() == true);
        REQUIRE(Meshes.TryBuild(Chunks) == true);
    }

    /// Prepare the touched chunks of a patch whose cells are in Grid.
    [[nodiscard]] VoxelChunkMeshUpdate Prepare(const VoxelEditPatch& patch) const
    {
        Array<VoxelChunkCoordinate> touched;
        REQUIRE(GetTouchedVoxelChunks(Grid, patch, touched).IsSuccess() == true);
        VoxelChunkMeshUpdate update;
        REQUIRE(Chunks.TryPrepareUpdate(Grid, touched.AsView(), update).IsSuccess() == true);
        return update;
    }

    void Publish(const VoxelEditPatch& patch)
    {
        VoxelChunkMeshUpdate update = Prepare(patch);
        REQUIRE(Meshes.TryStageUpdate(update) == true);
        Chunks.CommitUpdate(update);
        Meshes.PublishUpdate();
        RequireSameFaces(Meshes.GetMeshes(), Chunks);
    }

    VoxelEditPatch Edit(VoxelEditOperation operation, const VoxelCellBox& box, uint16 material = 0)
    {
        VoxelEditPatch patch;
        REQUIRE(
            TryApplyVoxelEdit(Grid, { .Operation = operation, .Box = box, .Material = material }, patch).IsSuccess() ==
            true);
        Publish(patch);
        return patch;
    }
};

/// Copy of one mesh that reads only the reported changes, as a renderer's buffer does.
struct FollowedMesh final
{
    uint64 Revision = 0;
    Array<foundation::math::Vector3> PositionGrid;
    Array<foundation::math::Vector3> NormalGrid;
    Array<foundation::math::Vector2> Uv;
    Array<uint32> Indices;

    /// Bring the copy to the mesh's revision.
    /// @return Elements copied.
    usize Follow(const VoxelMaterialMesh& mesh, const VoxelMaterialMeshChanges& changes)
    {
        REQUIRE(changes.BaseRevision <= changes.Revision);
        const bool isWhole = Revision < changes.BaseRevision;
        REQUIRE(PositionGrid.TryResize(mesh.PositionGrid.GetSize()) == true);
        REQUIRE(NormalGrid.TryResize(mesh.PositionGrid.GetSize()) == true);
        REQUIRE(Uv.TryResize(mesh.PositionGrid.GetSize()) == true);
        REQUIRE(Indices.TryResize(mesh.Indices.GetSize()) == true);
        usize copied = 0;
        const auto follow = [&](const VoxelMeshRange& range, usize count, const auto& copy) {
            for (usize index = range.First; index < usize{range.First} + range.Count && index < count; ++index)
            {
                copy(index);
                ++copied;
            }
        };
        const auto copyCorner = [&](usize index) {
            PositionGrid[index] = mesh.PositionGrid[index];
            NormalGrid[index] = mesh.NormalGrid[index];
            Uv[index] = mesh.Uv[index];
        };
        const auto copyIndex = [&](usize index) { Indices[index] = mesh.Indices[index]; };
        if (isWhole == true)
        {
            follow({ .First = 0, .Count = static_cast<uint32>(PositionGrid.GetSize()) },
                   PositionGrid.GetSize(),
                   copyCorner);
            follow({ .First = 0, .Count = static_cast<uint32>(Indices.GetSize()) }, Indices.GetSize(), copyIndex);
        }
        for (const VoxelMeshRange& range : changes.Corners)
        {
            follow(range, range.Revision > Revision && isWhole == false ? PositionGrid.GetSize() : 0, copyCorner);
        }
        for (const VoxelMeshRange& range : changes.Indices)
        {
            follow(range, range.Revision > Revision && isWhole == false ? Indices.GetSize() : 0, copyIndex);
        }
        Revision = changes.Revision;
        return copied;
    }
    [[nodiscard]] bool IsEqual(const VoxelMaterialMesh& mesh) const
    {
        bool isEqual =
            PositionGrid.GetSize() == mesh.PositionGrid.GetSize() && Indices.GetSize() == mesh.Indices.GetSize();
        for (usize index = 0; isEqual == true && index < PositionGrid.GetSize(); ++index)
        {
            isEqual = PositionGrid[index] == mesh.PositionGrid[index] && NormalGrid[index] == mesh.NormalGrid[index] &&
                      Uv[index] == mesh.Uv[index];
        }
        for (usize index = 0; isEqual == true && index < Indices.GetSize(); ++index)
        {
            isEqual = Indices[index] == mesh.Indices[index];
        }
        return isEqual;
    }
};

usize GetCornerCount(const VoxelMaterialMeshCache& meshes, uint16 material)
{
    const VoxelMaterialMesh* meshOrNull = meshes.FindMeshOrNull(material);
    return meshOrNull == nullptr ? 0 : meshOrNull->PositionGrid.GetSize();
}
} // namespace

TEST_CASE("Draw meshes start as an exact gather of every chunk", "[voxel][mesh][edit]")
{
    const EditedGrid edited;
    Array<VoxelMaterialMesh> expected;
    REQUIRE(TryBuildVoxelMaterialMeshes(edited.Chunks, expected) == true);
    const foundation::BorrowedView<const VoxelMaterialMesh> actual = edited.Meshes.GetMeshes();
    REQUIRE(actual.GetSize() == expected.GetSize());
    for (usize index = 0; index < expected.GetSize(); ++index)
    {
        CHECK(actual[index].Material == expected[index].Material);
        REQUIRE(actual[index].Indices.GetSize() == expected[index].Indices.GetSize());
        for (usize i = 0; i < expected[index].Indices.GetSize(); ++i)
        {
            REQUIRE(actual[index].Indices[i] == expected[index].Indices[i]);
        }
        REQUIRE(actual[index].PositionGrid.GetSize() == expected[index].PositionGrid.GetSize());
        for (usize i = 0; i < expected[index].PositionGrid.GetSize(); ++i)
        {
            REQUIRE(actual[index].PositionGrid[i] == expected[index].PositionGrid[i]);
        }
    }
    const VoxelMaterialMeshCache empty;
    CHECK(empty.GetMeshes().IsEmpty() == true);
}

TEST_CASE("Edits across chunk seams leave the draw meshes with the faces of a fresh gather", "[voxel][mesh][edit]")
{
    EditedGrid edited;
    constexpr uint32 SEAM = CHUNK_EDGE;
    // One cell in the corner that eight chunks share, then a box around it.
    const VoxelCellBox corner = VoxelCellBox::Single(SEAM - 1, SEAM - 1, SEAM - 1);
    const VoxelCellBox around
    {
        .Minimum = { .X = SEAM - 2, .Y = SEAM - 3, .Z = SEAM - 2 },
        .Maximum = { .X = SEAM + 1, .Y = SEAM + 1, .Z = SEAM + 1 },
    };
    Array<VoxelEditPatch> patches;
    REQUIRE(patches.TryAdd(edited.Edit(VoxelEditOperation::Add, corner, SPARE)) == true);
    REQUIRE(patches.TryAdd(edited.Edit(VoxelEditOperation::Paint, around, SPARE)) == true);
    REQUIRE(patches.TryAdd(edited.Edit(VoxelEditOperation::Add, around, GRASS)) == true);
    REQUIRE(patches.TryAdd(edited.Edit(VoxelEditOperation::Paint, corner, GROUND)) == true);
    REQUIRE(patches.TryAdd(edited.Edit(VoxelEditOperation::Remove, corner)) == true);
    REQUIRE(patches.TryAdd(edited.Edit(VoxelEditOperation::Remove, around)) == true);
    for (usize index = patches.GetSize(); index-- > 0;)
    {
        REQUIRE(TryUndoVoxelEdit(edited.Grid, patches[index]).IsSuccess() == true);
        edited.Publish(patches[index]);
    }
    for (const VoxelEditPatch& patch : patches)
    {
        REQUIRE(TryRedoVoxelEdit(edited.Grid, patch).IsSuccess() == true);
        edited.Publish(patch);
    }
}

TEST_CASE("Many small edits keep the draw meshes exact and their storage bounded", "[voxel][mesh][edit]")
{
    EditedGrid edited;
    // A linear congruential sequence, so that every host makes the same edits.
    constexpr uint32 MULTIPLIER = 1664525;
    constexpr uint32 INCREMENT = 1013904223;
    constexpr uint32 HIGH_BITS = 16;
    constexpr usize EDITS = 200;
    uint32 state = 1;
    const auto next = [&](uint32 bound) noexcept -> uint32 {
        state = state * MULTIPLIER + INCREMENT;
        return (state >> HIGH_BITS) % bound;
    };
    usize applied = 0;
    for (usize edit = 0; edit < EDITS; ++edit)
    {
        const VoxelCellCoordinate minimum{ .X = next(SIZE_X - 2), .Y = next(SIZE_Y - 2), .Z = next(SIZE_Z - 2) };
        const VoxelEditRequest request
        {
            .Operation = static_cast<VoxelEditOperation>(next(3)),
            .Box =
            {
                .Minimum = minimum,
                .Maximum = { .X = minimum.X + next(3), .Y = minimum.Y + next(3), .Z = minimum.Z + next(3) },
            },
            .Material = static_cast<uint16>(1 + next(SPARE)),
        };
        VoxelEditPatch patch;
        // A box without a cell to change is refused, which is part of the sequence.
        if (TryApplyVoxelEdit(edited.Grid, request, patch).IsSuccess() == true)
        {
            edited.Publish(patch);
            ++applied;
        }
    }
    CHECK(applied > EDITS / 2);

    // Repeating one edit reuses the corners it freed.
    const VoxelCellBox box{ .Minimum = { .X = 14, .Y = 17, .Z = 14 }, .Maximum = { .X = 17, .Y = 20, .Z = 17 } };
    VoxelEditPatch cleared;
    if (TryApplyVoxelEdit(edited.Grid, { .Operation = VoxelEditOperation::Remove, .Box = box }, cleared).IsSuccess() ==
        true)
    {
        edited.Publish(cleared);
    }
    static_cast<void>(edited.Edit(VoxelEditOperation::Add, box, SPARE));
    const usize corners = GetCornerCount(edited.Meshes, SPARE);
    REQUIRE(corners > 0);
    constexpr usize REPEATS = 8;
    for (usize repeat = 0; repeat < REPEATS; ++repeat)
    {
        static_cast<void>(edited.Edit(VoxelEditOperation::Remove, box));
        static_cast<void>(edited.Edit(VoxelEditOperation::Add, box, SPARE));
        CHECK(GetCornerCount(edited.Meshes, SPARE) == corners);
    }
}

TEST_CASE("An edit leaves the arrays of a material without changed faces as they were", "[voxel][mesh][edit]")
{
    EditedGrid edited;
    const VoxelMaterialMesh* groundOrNull = edited.Meshes.FindMeshOrNull(GROUND);
    REQUIRE(groundOrNull != nullptr);
    Array<uint32> indices;
    REQUIRE(indices.TryAddRange(groundOrNull->Indices.AsView()) == true);
    Array<foundation::math::Vector3> positions;
    REQUIRE(positions.TryAddRange(groundOrNull->PositionGrid.AsView()) == true);

    // Paint grass above the ground on a chunk seam at the grid's edge, where the same chunks also draw ground.
    // The painted material sorts after grass, and removing it again moves no ground face either.
    const VoxelCellBox box
    {
        .Minimum = { .X = CHUNK_EDGE - 2, .Y = GROUND_CELLS - 1, .Z = 0 },
        .Maximum = { .X = CHUNK_EDGE + 1, .Y = GROUND_CELLS - 1, .Z = 2 },
    };
    static_cast<void>(edited.Edit(VoxelEditOperation::Paint, box, SPARE));
    static_cast<void>(edited.Edit(VoxelEditOperation::Paint, box, GRASS));

    groundOrNull = edited.Meshes.FindMeshOrNull(GROUND);
    REQUIRE(groundOrNull != nullptr);
    REQUIRE(groundOrNull->Indices.GetSize() == indices.GetSize());
    REQUIRE(groundOrNull->PositionGrid.GetSize() == positions.GetSize());
    usize differentCount = 0;
    for (usize index = 0; index < indices.GetSize(); ++index)
    {
        differentCount += groundOrNull->Indices[index] == indices[index] ? 0U : 1U;
    }
    for (usize index = 0; index < positions.GetSize(); ++index)
    {
        differentCount += groundOrNull->PositionGrid[index] == positions[index] ? 0U : 1U;
    }
    CHECK(differentCount == 0);
}

TEST_CASE("A staged draw update changes no face until it is published", "[voxel][mesh][edit]")
{
    EditedGrid edited;
    VoxelEditPatch patch;
    const VoxelCellBox cell = VoxelCellBox::Single(CHUNK_EDGE, GROUND_CELLS, CHUNK_EDGE);
    REQUIRE(
        TryApplyVoxelEdit(edited.Grid, { .Operation = VoxelEditOperation::Add, .Box = cell, .Material = SPARE }, patch)
            .IsSuccess() == true);
    VoxelChunkMeshUpdate update = edited.Prepare(patch);
    REQUIRE(update.Chunks.GetSize() > 1);
    REQUIRE(edited.Meshes.TryStageUpdate(update) == true);
    CHECK(edited.Meshes.FindMeshOrNull(SPARE) == nullptr);
    RequireSameFaces(edited.Meshes.GetMeshes(), edited.Chunks);

    edited.Meshes.DiscardUpdate();
    edited.Meshes.PublishUpdate(); // Nothing is staged.
    RequireSameFaces(edited.Meshes.GetMeshes(), edited.Chunks);

    // A refused update also drops the one staged before it.
    REQUIRE(edited.Meshes.TryStageUpdate(update) == true);
    VoxelChunkMeshUpdate invalid = edited.Prepare(patch);
    invalid.Chunks[1] = invalid.Chunks[0];
    CHECK(edited.Meshes.TryStageUpdate(invalid) == false);
    invalid.Chunks[1] = { .X = SIZE_X };
    CHECK(edited.Meshes.TryStageUpdate(invalid) == false);
    edited.Meshes.PublishUpdate();
    RequireSameFaces(edited.Meshes.GetMeshes(), edited.Chunks);

    // Published, the material appears. Removing its last cell takes it away again.
    REQUIRE(edited.Meshes.TryStageUpdate(update) == true);
    edited.Chunks.CommitUpdate(update);
    edited.Meshes.PublishUpdate();
    RequireSameFaces(edited.Meshes.GetMeshes(), edited.Chunks);
    REQUIRE(edited.Meshes.FindMeshOrNull(SPARE) != nullptr);
    static_cast<void>(edited.Edit(VoxelEditOperation::Remove, cell));
    CHECK(edited.Meshes.FindMeshOrNull(SPARE) == nullptr);
}

TEST_CASE("Copies that follow the reported changes equal the draw meshes", "[voxel][mesh][edit]")
{
    EditedGrid edited;
    const auto getMesh = [&]() -> const VoxelMaterialMesh& { return edited.Meshes.GetMeshes()[0]; };
    const auto getChanges = [&]() -> const VoxelMaterialMeshChanges& { return edited.Meshes.GetChanges()[0]; };
    REQUIRE(edited.Meshes.GetChanges().GetSize() == edited.Meshes.GetMeshes().GetSize());
    CHECK(getChanges().Revision == 1);
    CHECK(getChanges().Corners.IsEmpty() == true);
    // Copies that follow every edit, every third one, and too few for the history.
    constexpr usize COPIES = 3;
    constexpr usize RARE = VoxelMaterialMeshCache::CHANGE_HISTORY + 1;
    const foundation::StaticArray<usize, COPIES> periods{{1, 3, RARE}};
    foundation::StaticArray<FollowedMesh, COPIES> copies{};
    for (FollowedMesh& copy : copies)
    {
        copy.Follow(getMesh(), getChanges());
        REQUIRE(copy.IsEqual(getMesh()) == true);
    }
    const uint16 material = getMesh().Material;
    const usize whole = getMesh().PositionGrid.GetSize() + getMesh().Indices.GetSize();
    constexpr usize EDITS = 2 * RARE;
    for (usize edit = 0; edit < EDITS; ++edit)
    {
        // Alternately dig a hole through the surface and fill an older one, away from the grid's corner chunks.
        const uint32 x = static_cast<uint32>(3 + 2 * (edit / 2));
        const VoxelCellBox box
        {
            .Minimum = { .X = x, .Y = GROUND_CELLS - 3, .Z = 4 },
            .Maximum = { .X = x, .Y = GROUND_CELLS - 1, .Z = 5 },
        };
        const uint64 before = getChanges().Revision;
        static_cast<void>(edited.Edit(edit % 2 == 0 ? VoxelEditOperation::Remove : VoxelEditOperation::Add,
                                      box,
                                      edit % 2 == 0 ? 0 : material));
        CHECK(getChanges().Revision == before + 1);
        CHECK(getChanges().Revision - getChanges().BaseRevision <= VoxelMaterialMeshCache::CHANGE_HISTORY);
        for (usize index = 0; index < COPIES; ++index)
        {
            if ((edit + 1) % periods[index] != 0)
            {
                continue;
            }
            const usize copied = copies[index].Follow(getMesh(), getChanges());
            CHECK(copies[index].IsEqual(getMesh()) == true);
            CHECK((index != 0 || copied < whole / 2));
        }
    }
}

TEST_CASE("Only published updates of a mesh give it a new revision", "[voxel][mesh][edit]")
{
    EditedGrid edited;
    const auto getRevision = [&](uint16 material) -> uint64 {
        for (usize index = 0; index < edited.Meshes.GetMeshes().GetSize(); ++index)
        {
            if (edited.Meshes.GetMeshes()[index].Material == material)
            {
                return edited.Meshes.GetChanges()[index].Revision;
            }
        }
        return 0;
    };
    VoxelEditPatch patch;
    const VoxelCellBox cell = VoxelCellBox::Single(CHUNK_EDGE, GROUND_CELLS, CHUNK_EDGE);
    REQUIRE(
        TryApplyVoxelEdit(edited.Grid, { .Operation = VoxelEditOperation::Add, .Box = cell, .Material = SPARE }, patch)
            .IsSuccess() == true);
    const VoxelChunkMeshUpdate update = edited.Prepare(patch);
    REQUIRE(edited.Meshes.TryStageUpdate(update) == true);
    edited.Meshes.DiscardUpdate();
    edited.Meshes.PublishUpdate();
    CHECK(getRevision(GRASS) == 1);
    edited.Publish(patch);
    CHECK(getRevision(GRASS) == 2);
    CHECK(getRevision(SPARE) == 2);
    CHECK(getRevision(GROUND) == 1);
}
} // namespace ludus::content::voxel::tests
