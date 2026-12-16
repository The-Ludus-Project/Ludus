// T2 patch preparation: shared index pattern, anchor-relative positions, seams across pages and
// patches, halo normals, persistent material phase, palette weights and failure preservation,
// on the Lagazuoi DEM crop cooked at negative page addresses and on small synthetic revisions.

#include "terrain_motion_precision.h"
#include "terrain_test_fixtures.h"

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using namespace ludus::graphics::terrain;
using namespace ludus::graphics::terrain::testing;
namespace content_terrain = ludus::content::terrain;
namespace math = ludus::foundation::math;

namespace
{
constexpr uint32 LAGAZUOI_PAGE_CELLS = 30;
constexpr uint32 LAGAZUOI_PATCH_CELLS = 15;
constexpr content_terrain::TerrainTileAddress NEGATIVE_FIRST_PAGE{-1, -1};

/// Every sample's prepared vertex, keyed by its field index; written once and compared on every repeat.
struct SeamRecord final
{
    TerrainVertex Vertex{};
    bool IsWritten = false;
};

usize GetFieldIndex(const content_terrain::TerrainFieldGrid& grid, uint32 column, uint32 row)
{
    return static_cast<usize>(row) * grid.Columns + column;
}

bool AreBitwiseEqual(const TerrainVertex& first, const TerrainVertex& second)
{
    return first.PositionAnchor == second.PositionAnchor && first.NormalWorld == second.NormalWorld &&
           first.MaterialMetres == second.MaterialMetres && first.Weights == second.Weights;
}

/// Decoded heights over the whole revision field, from its pages.
Array<float64> DecodeField(const CookedFixture& fixture)
{
    const content_terrain::TerrainRevisionLayout& layout = fixture.Manifest.GetLayout();
    Array<float64> heights;
    REQUIRE(heights.TryResize(usize{fixture.Grid.Columns} * fixture.Grid.Rows, 0) == true);
    for (usize index = 0; index < fixture.Manifest.GetPageRecords().GetSize(); ++index)
    {
        content_terrain::TerrainPage page;
        REQUIRE(TryReadFixturePage(fixture, index, page) == true);
        const uint32 firstColumn = static_cast<uint32>(index % layout.PagesX) * layout.CellsPerPage;
        const uint32 firstRow = static_cast<uint32>(index / layout.PagesX) * layout.CellsPerPage;
        for (uint32 row = 0; row <= layout.CellsPerPage; ++row)
        {
            for (uint32 column = 0; column <= layout.CellsPerPage; ++column)
            {
                float64 height = 0;
                REQUIRE(content_terrain::TryGetTerrainPageHeight(page,
                                                                 static_cast<int32>(column),
                                                                 static_cast<int32>(row),
                                                                 height) ==
                        content_terrain::TerrainCookStatus::Success);
                heights[GetFieldIndex(fixture.Grid, firstColumn + column, firstRow + row)] = height;
            }
        }
    }
    return heights;
}

/// Reference normal over the decoded field: central differences, one-sided at the domain edge, as the Editor
/// terrain mesh and tests/sdk_consumer/terrain_readback_corpus.cpp compute it.
// Column then row, as everywhere in the field.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
math::Vector3d ComputeReferenceNormal(const content_terrain::TerrainFieldGrid& grid,
                                      const Array<float64>& heights,
                                      uint32 column,
                                      uint32 row)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const uint32 previousColumn = column == 0 ? column : column - 1;
    const uint32 nextColumn = math::Min(column + 1, grid.Columns - 1);
    const uint32 previousRow = row == 0 ? row : row - 1;
    const uint32 nextRow = math::Min(row + 1, grid.Rows - 1);
    const math::Vector3d tangentX{
        static_cast<float64>(nextColumn - previousColumn) * static_cast<float64>(grid.SpacingXMetres),
        heights[GetFieldIndex(grid, nextColumn, row)] - heights[GetFieldIndex(grid, previousColumn, row)],
        0};
    const math::Vector3d tangentZ{
        0,
        heights[GetFieldIndex(grid, column, nextRow)] - heights[GetFieldIndex(grid, column, previousRow)],
        static_cast<float64>(nextRow - previousRow) * static_cast<float64>(grid.SpacingZMetres)};
    const math::Vector3d normal = math::Cross(tangentZ, tangentX);
    const float64 length = math::Length(normal);
    return {normal.X / length, normal.Y / length, normal.Z / length};
}

/// Flat field cooked into PagesX x PagesZ pages; heights rise by one quantum per column.
CookedFixture CookRamp(uint32 pagesX, uint32 pagesZ, uint32 cellsPerPage, content_terrain::TerrainTileAddress first)
{
    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.FirstPage = first;
    layout.PagesX = pagesX;
    layout.PagesZ = pagesZ;
    layout.CellsPerPage = cellsPerPage;
    layout.SpacingMetres = 2;
    layout.Codec =
    {
        .Encoding = content_terrain::TerrainHeightEncoding::Signed32,
        .OriginMetres = 0,
        .QuantumMetres = 0.0625F,
    };
    const uint32 columns = pagesX * cellsPerPage + 1;
    const uint32 rows = pagesZ * cellsPerPage + 1;
    Array<float32> field;
    REQUIRE(field.TryResize(usize{columns} * rows) == true);
    for (uint32 row = 0; row < rows; ++row)
    {
        for (uint32 column = 0; column < columns; ++column)
        {
            field[usize{row} * columns + column] = static_cast<float32>(column) * 0.0625F + static_cast<float32>(row);
        }
    }
    CookedFixture fixture;
    REQUIRE(TryCookField(layout, field.AsView(), fixture) == true);
    return fixture;
}
} // namespace

TEST_CASE("Terrain patch indices use the canonical upward diagonal of the tile mesh export", "[terrain][t2]")
{
    const StaticArray<uint32, 5> cellCounts{
        {1, 2, 7, DEFAULT_TERRAIN_RENDER_PATCH_CELLS, MAX_TERRAIN_RENDER_PATCH_CELLS}};
    for (const uint32 cells : cellCounts)
    {
        CAPTURE(cells);
        const usize samples = usize{cells} + 1;
        Array<uint16> indices;
        REQUIRE(indices.TryResize(usize{cells} * cells * 6) == true);
        REQUIRE(TryBuildTerrainPatchIndices(cells, indices.AsView()) == TerrainRenderStatus::Success);
        for (usize triangle = 0; triangle < indices.GetSize() / 3; ++triangle)
        {
            const uint16 a = indices[triangle * 3];
            const uint16 b = indices[triangle * 3 + 1];
            const uint16 c = indices[triangle * 3 + 2];
            REQUIRE(usize{a} < samples * samples);
            REQUIRE(usize{b} < samples * samples);
            REQUIRE(usize{c} < samples * samples);
            // Upward winding in the XZ plane: cross(b - a, c - a).Y > 0 for X = column and Z = row.
            const int64 abX = int64{b % static_cast<uint16>(samples)} - a % static_cast<uint16>(samples);
            const int64 abZ = int64{b / static_cast<uint16>(samples)} - a / static_cast<uint16>(samples);
            const int64 acX = int64{c % static_cast<uint16>(samples)} - a % static_cast<uint16>(samples);
            const int64 acZ = int64{c / static_cast<uint16>(samples)} - a / static_cast<uint16>(samples);
            REQUIRE(abZ * acX - abX * acZ > 0);
        }
    }

    // A patch the size of a tile reproduces TryExportTerrainTileMesh's indices exactly.
    const CookedFixture fixture = CookRamp(1, 1, 4, {0, 0});
    content_terrain::TerrainPage page;
    REQUIRE(TryReadFixturePage(fixture, 0, page) == true);
    const content_terrain::TerrainTileMeshCounts counts = content_terrain::GetTerrainTileMeshCounts(page.GetTile());
    Array<math::Vector3d> positions;
    Array<uint32> exported;
    REQUIRE(positions.TryResize(counts.Positions) == true);
    REQUIRE(exported.TryResize(counts.Indices) == true);
    REQUIRE(content_terrain::TryExportTerrainTileMesh(page.GetTile(), {0, 0}, positions.AsView(), exported.AsView()) ==
            content_terrain::TerrainTileStatus::Success);
    Array<uint16> indices;
    REQUIRE(indices.TryResize(counts.Indices) == true);
    REQUIRE(TryBuildTerrainPatchIndices(4, indices.AsView()) == TerrainRenderStatus::Success);
    for (usize index = 0; index < counts.Indices; ++index)
    {
        REQUIRE(uint32{indices[index]} == exported[index]);
    }

    Array<uint16> untouched;
    REQUIRE(untouched.TryResize(6, 7) == true);
    CHECK(TryBuildTerrainPatchIndices(0, untouched.AsView()) == TerrainRenderStatus::InvalidArgument);
    CHECK(TryBuildTerrainPatchIndices(MAX_TERRAIN_RENDER_PATCH_CELLS + 1, untouched.AsView()) ==
          TerrainRenderStatus::InvalidArgument);
    CHECK(TryBuildTerrainPatchIndices(2, untouched.AsView()) == TerrainRenderStatus::InvalidStorage);
    for (const uint16 value : untouched)
    {
        CHECK(value == 7);
    }
}

TEST_CASE("Terrain patch grids divide pages and bound the material phase", "[terrain][t2]")
{
    const CookedFixture fixture = CookRamp(3, 2, 8, {0, 0});
    const content_terrain::TerrainRevisionLayout& layout = fixture.Manifest.GetLayout();
    TerrainPatchGrid grid;
    REQUIRE(TryGetTerrainPatchGrid(layout, { .CellsPerPatch = 4, .MaterialPhaseSamples = 64 }, grid) ==
            TerrainRenderStatus::Success);
    CHECK(grid.PatchesPerPageAxis == 2);
    CHECK(grid.PatchesX == 6);
    CHECK(grid.PatchesZ == 4);
    CHECK(grid.VerticesPerPatch == 25);
    CHECK(grid.IndicesPerPatch == 96);

    const TerrainPatchGrid sentinel{ .PatchesPerPageAxis = 9 };
    grid = sentinel;
    // Patch size must divide the page; the phase must be a multiple of the patch and at most 8192 m.
    const StaticArray<TerrainPatchMeshLayout, 4> invalidLayouts{{
        { .CellsPerPatch = 3, .MaterialPhaseSamples = 48 },
        { .CellsPerPatch = 0, .MaterialPhaseSamples = 48 },
        { .CellsPerPatch = 4, .MaterialPhaseSamples = 6 },
        { .CellsPerPatch = 4, .MaterialPhaseSamples = 8192 },
    }};
    for (const TerrainPatchMeshLayout& mesh : invalidLayouts)
    {
        CHECK(TryGetTerrainPatchGrid(layout, mesh, grid) == TerrainRenderStatus::InvalidArgument);
        CHECK(grid.PatchesPerPageAxis == sentinel.PatchesPerPageAxis);
    }
}

TEST_CASE("Lagazuoi patches decode the cooked heights with bit-identical seams and halo normals", "[terrain][t2]")
{
    CookedFixture fixture;
    REQUIRE(TryCookLagazuoi(LAGAZUOI_PAGE_CELLS, NEGATIVE_FIRST_PAGE, fixture) == true);
    const content_terrain::TerrainRevisionLayout& layout = fixture.Manifest.GetLayout();
    REQUIRE(layout.PagesX == 2);
    REQUIRE(layout.PagesZ == 2);
    const TerrainPatchMeshLayout mesh{ .CellsPerPatch = LAGAZUOI_PATCH_CELLS, .MaterialPhaseSamples = 30 };
    TerrainPatchGrid grid;
    REQUIRE(TryGetTerrainPatchGrid(layout, mesh, grid) == TerrainRenderStatus::Success);
    REQUIRE(grid.PatchesX == 4);

    // Anchor at the crop's centre sample. With first page (-1, -1) and 30 cells, field sample (0, 0) is global
    // sample (-30, -30), so the centre is global (0, 0).
    const TerrainRenderAnchor anchor{ .Sample = {0, 0}, .HeightMetres = 2500 };
    const Array<float64> decoded = DecodeField(fixture);
    Array<SeamRecord> seams;
    REQUIRE(seams.TryResize(decoded.GetSize()) == true);
    Array<TerrainVertex> vertices;
    REQUIRE(vertices.TryResize(grid.VerticesPerPatch) == true);
    usize sharedChecks = 0;
    float64 largestSourceError = 0;
    float64 largestNormalError = 0;
    for (usize pageIndex = 0; pageIndex < fixture.Manifest.GetPageRecords().GetSize(); ++pageIndex)
    {
        content_terrain::TerrainPage page;
        REQUIRE(TryReadFixturePage(fixture, pageIndex, page) == true);
        const uint32 pageColumn = static_cast<uint32>(pageIndex % layout.PagesX);
        const uint32 pageRow = static_cast<uint32>(pageIndex / layout.PagesX);
        for (uint32 patchRow = 0; patchRow < grid.PatchesPerPageAxis; ++patchRow)
        {
            for (uint32 patchColumn = 0; patchColumn < grid.PatchesPerPageAxis; ++patchColumn)
            {
                REQUIRE(TryPrepareTerrainPatchVertices(layout,
                                                       page,
                                                       patchColumn,
                                                       patchRow,
                                                       mesh,
                                                       anchor,
                                                       {},
                                                       vertices.AsView()) == TerrainRenderStatus::Success);
                for (usize vertex = 0; vertex < vertices.GetSize(); ++vertex)
                {
                    const uint32 column = pageColumn * LAGAZUOI_PAGE_CELLS + patchColumn * LAGAZUOI_PATCH_CELLS +
                                          static_cast<uint32>(vertex % (LAGAZUOI_PATCH_CELLS + 1));
                    const uint32 row = pageRow * LAGAZUOI_PAGE_CELLS + patchRow * LAGAZUOI_PATCH_CELLS +
                                       static_cast<uint32>(vertex / (LAGAZUOI_PATCH_CELLS + 1));
                    const usize field = GetFieldIndex(fixture.Grid, column, row);
                    const TerrainVertex& prepared = vertices[vertex];
                    const int64 globalX = int64{column} - LAGAZUOI_PAGE_CELLS;
                    const int64 globalZ = int64{row} - LAGAZUOI_PAGE_CELLS;
                    CHECK(prepared.PositionAnchor.X == static_cast<float32>(static_cast<float64>(globalX) * 10));
                    CHECK(prepared.PositionAnchor.Z == static_cast<float32>(static_cast<float64>(globalZ) * 10));
                    CHECK(prepared.PositionAnchor.Y == static_cast<float32>(decoded[field] - anchor.HeightMetres));
                    largestSourceError =
                        math::Max(largestSourceError,
                                  math::Abs(decoded[field] - static_cast<float64>(fixture.FieldMetres[field])));
                    const math::Vector3d reference = ComputeReferenceNormal(fixture.Grid, decoded, column, row);
                    largestNormalError = math::Max(
                        largestNormalError,
                        math::Max(math::Abs(reference.X - static_cast<float64>(prepared.NormalWorld.X)),
                                  math::Max(math::Abs(reference.Y - static_cast<float64>(prepared.NormalWorld.Y)),
                                            math::Abs(reference.Z - static_cast<float64>(prepared.NormalWorld.Z)))));
                    CHECK(prepared.Weights == math::Vector4{1, 0, 0, 0});
                    SeamRecord& seam = seams[field];
                    if (seam.IsWritten == true)
                    {
                        // Shared samples have one position, normal and material coordinate, except that the
                        // material phase may restart at a patch boundary (checked separately).
                        CHECK(seam.Vertex.PositionAnchor == prepared.PositionAnchor);
                        CHECK(seam.Vertex.NormalWorld == prepared.NormalWorld);
                        ++sharedChecks;
                    }
                    seam.Vertex = prepared;
                    seam.IsWritten = true;
                }
            }
        }
    }
    for (const SeamRecord& seam : seams)
    {
        REQUIRE(seam.IsWritten == true);
    }
    // Interior patch edges and page edges both repeat samples: 3 shared lines per axis of 61 samples each,
    // with 9 four-way corners counted three extra times.
    CHECK(sharedChecks == 3 * 61 * 2 + 9);
    CHECK(largestSourceError <= static_cast<float64>(LAGAZUOI_QUANTUM_METRES) * 0.5 + 1e-4);
    CHECK(largestNormalError < 1e-6);
}

TEST_CASE("Moving the render anchor shifts positions and keeps the material phase", "[terrain][t2]")
{
    CookedFixture fixture;
    REQUIRE(TryCookLagazuoi(LAGAZUOI_PAGE_CELLS, NEGATIVE_FIRST_PAGE, fixture) == true);
    const content_terrain::TerrainRevisionLayout& layout = fixture.Manifest.GetLayout();
    const TerrainPatchMeshLayout mesh{ .CellsPerPatch = LAGAZUOI_PATCH_CELLS, .MaterialPhaseSamples = 30 };
    TerrainPatchGrid grid;
    REQUIRE(TryGetTerrainPatchGrid(layout, mesh, grid) == TerrainRenderStatus::Success);
    content_terrain::TerrainPage page;
    REQUIRE(TryReadFixturePage(fixture, 0, page) == true);
    Array<TerrainVertex> first;
    Array<TerrainVertex> second;
    REQUIRE(first.TryResize(grid.VerticesPerPatch) == true);
    REQUIRE(second.TryResize(grid.VerticesPerPatch) == true);
    for (uint32 patchColumn = 0; patchColumn < grid.PatchesPerPageAxis; ++patchColumn)
    {
        REQUIRE(TryPrepareTerrainPatchVertices(layout,
                                               page,
                                               patchColumn,
                                               1,
                                               mesh,
                                               { .Sample = {0, 0}, .HeightMetres = 2400 },
                                               {},
                                               first.AsView()) == TerrainRenderStatus::Success);
        REQUIRE(TryPrepareTerrainPatchVertices(layout,
                                               page,
                                               patchColumn,
                                               1,
                                               mesh,
                                               { .Sample = {-7, 3}, .HeightMetres = 2450 },
                                               {},
                                               second.AsView()) == TerrainRenderStatus::Success);
        for (usize vertex = 0; vertex < first.GetSize(); ++vertex)
        {
            CHECK(second[vertex].PositionAnchor.X == first[vertex].PositionAnchor.X + 70);
            CHECK(second[vertex].PositionAnchor.Z == first[vertex].PositionAnchor.Z - 30);
            CHECK(second[vertex].PositionAnchor.Y == first[vertex].PositionAnchor.Y - 50);
            CHECK(second[vertex].MaterialMetres == first[vertex].MaterialMetres);
            CHECK(second[vertex].NormalWorld == first[vertex].NormalWorld);
            // Global column of the vertex modulo the 30-sample phase, times 10 m.
            const int64 globalColumn = -30 + int64{patchColumn} * LAGAZUOI_PATCH_CELLS +
                                       static_cast<int64>(vertex % (LAGAZUOI_PATCH_CELLS + 1));
            // The patch origin's phase is (-30 + 15 * patchColumn) mod 30, so the coordinate grows from it.
            CHECK(first[vertex].MaterialMetres.X == static_cast<float32>((globalColumn + 30) * 10));
        }
    }
}

TEST_CASE("Patch vertices carry quantized palette weights from TryBuildTerrainPatchPalettes", "[terrain][t2]")
{
    CookedFixture fixture;
    REQUIRE(TryCookLagazuoi(LAGAZUOI_PAGE_CELLS, NEGATIVE_FIRST_PAGE, fixture) == true);
    const content_terrain::TerrainRevisionLayout& layout = fixture.Manifest.GetLayout();
    const content_terrain::TerrainFieldGrid& field = fixture.Grid;
    // Three elevation bands with feathered edges: grass below 2450 m, scree around 2550 m, rock above.
    const StaticArray<content_terrain::TerrainMaterialRule, 3> rules{{
        {
            .MaterialId = 10,
            .Weight = 1,
            .ElevationMetres =
            {
                .Minimum = -content_terrain::TERRAIN_MATERIAL_RANGE_UNBOUNDED,
                .Maximum = 2450,
                .FeatherWidth = 40,
            },
            .Slope = {},
            .Wetness = {},
        },
        {
            .MaterialId = 20,
            .Weight = 1,
            .ElevationMetres = { .Minimum = 2450, .Maximum = 2600, .FeatherWidth = 40 },
            .Slope = {},
            .Wetness = {},
        },
        {
            .MaterialId = 30,
            .Weight = 1,
            .ElevationMetres =
            {
                .Minimum = 2600,
                .Maximum = content_terrain::TERRAIN_MATERIAL_RANGE_UNBOUNDED,
                .FeatherWidth = 40,
            },
            .Slope = {},
            .Wetness = {},
        },
    }};
    const usize samples = fixture.FieldMetres.GetSize();
    Array<float32> zeros;
    REQUIRE(zeros.TryResize(samples, 0) == true);
    Array<float32> ruleWeights;
    REQUIRE(ruleWeights.TryResize(rules.GetSize() * samples) == true);
    content_terrain::TerrainMaterialWeightSummary weightSummary;
    REQUIRE(content_terrain::TryEvaluateTerrainMaterialWeights(
                field,
                {rules.GetData(), rules.GetSize()},
                { .ElevationMetres = fixture.FieldMetres.AsView(), .Slope = zeros.AsView(), .Wetness = zeros.AsView() },
                ruleWeights.AsView(),
                weightSummary) == content_terrain::TerrainMaterialStatus::Success);
    const TerrainPatchMeshLayout mesh{ .CellsPerPatch = LAGAZUOI_PATCH_CELLS, .MaterialPhaseSamples = 30 };
    TerrainPatchGrid grid;
    REQUIRE(TryGetTerrainPatchGrid(layout, mesh, grid) == TerrainRenderStatus::Success);
    const usize patches = usize{grid.PatchesX} * grid.PatchesZ;
    Array<content_terrain::TerrainPatchPalette> palettes;
    Array<content_terrain::TerrainMaterialWeights> weights;
    REQUIRE(palettes.TryResize(patches) == true);
    REQUIRE(weights.TryResize(patches * grid.VerticesPerPatch) == true);
    content_terrain::TerrainPaletteSummary paletteSummary;
    REQUIRE(content_terrain::TryBuildTerrainPatchPalettes(field,
                                                          { .CellsPerPatch = LAGAZUOI_PATCH_CELLS, .HaloSamples = 1 },
                                                          {rules.GetData(), rules.GetSize()},
                                                          ruleWeights.AsView(),
                                                          palettes.AsView(),
                                                          weights.AsView(),
                                                          paletteSummary) ==
            content_terrain::TerrainMaterialStatus::Success);

    // Page 3 is the south-east page; its patch (1, 0) is revision patch (row 2, column 3).
    content_terrain::TerrainPage page;
    REQUIRE(TryReadFixturePage(fixture, 3, page) == true);
    const usize revisionPatch = usize{2} * grid.PatchesX + 3;
    const BorrowedView<const content_terrain::TerrainMaterialWeights> block{weights.GetData() +
                                                                                revisionPatch * grid.VerticesPerPatch,
                                                                            grid.VerticesPerPatch};
    Array<TerrainVertex> vertices;
    REQUIRE(vertices.TryResize(grid.VerticesPerPatch) == true);
    REQUIRE(
        TryPrepareTerrainPatchVertices(layout, page, 1, 0, mesh, { .HeightMetres = 2500 }, block, vertices.AsView()) ==
        TerrainRenderStatus::Success);
    for (usize vertex = 0; vertex < vertices.GetSize(); ++vertex)
    {
        const math::Vector4 expected{static_cast<float32>(block[vertex].Channels[0]) / 255,
                                     static_cast<float32>(block[vertex].Channels[1]) / 255,
                                     static_cast<float32>(block[vertex].Channels[2]) / 255,
                                     static_cast<float32>(block[vertex].Channels[3]) / 255};
        CHECK(vertices[vertex].Weights == expected);
    }

    // Weights that do not sum to one are rejected and leave the output unchanged.
    Array<content_terrain::TerrainMaterialWeights> broken =
        Array<content_terrain::TerrainMaterialWeights>::FromRange(block);
    broken[5].Channels[0] = static_cast<uint8>(broken[5].Channels[0] ^ 1U);
    const Array<TerrainVertex> before = Array<TerrainVertex>::FromRange(vertices.AsView());
    CHECK(TryPrepareTerrainPatchVertices(layout,
                                         page,
                                         1,
                                         0,
                                         mesh,
                                         { .HeightMetres = 2500 },
                                         broken.AsView(),
                                         vertices.AsView()) == TerrainRenderStatus::PaletteMismatch);
    for (usize vertex = 0; vertex < vertices.GetSize(); ++vertex)
    {
        CHECK(AreBitwiseEqual(vertices[vertex], before[vertex]) == true);
    }
}

TEST_CASE("Patch preparation failures leave the output unchanged", "[terrain][t2]")
{
    const CookedFixture fixture = CookRamp(2, 1, 8, {4, -2});
    const content_terrain::TerrainRevisionLayout& layout = fixture.Manifest.GetLayout();
    const TerrainPatchMeshLayout mesh{ .CellsPerPatch = 4, .MaterialPhaseSamples = 16 };
    content_terrain::TerrainPage page;
    REQUIRE(TryReadFixturePage(fixture, 1, page) == true);
    Array<TerrainVertex> vertices;
    REQUIRE(vertices.TryResize(25) == true);
    const TerrainVertex sentinel{ .PositionAnchor = {9, 9, 9} };
    for (TerrainVertex& vertex : vertices)
    {
        vertex = sentinel;
    }
    const auto requireUnchanged = [&]() {
        for (const TerrainVertex& vertex : vertices)
        {
            REQUIRE(AreBitwiseEqual(vertex, sentinel) == true);
        }
    };
    const TerrainRenderAnchor anchor{ .Sample = {32, -16} };
    CHECK(TryPrepareTerrainPatchVertices(layout, page, 2, 0, mesh, anchor, {}, vertices.AsView()) ==
          TerrainRenderStatus::InvalidArgument);
    CHECK(TryPrepareTerrainPatchVertices(layout, page, 0, 0, mesh, anchor, {}, {vertices.GetData(), 24}) ==
          TerrainRenderStatus::InvalidStorage);
    content_terrain::TerrainRevisionLayout shifted = layout;
    shifted.FirstPage.X = 6;
    CHECK(TryPrepareTerrainPatchVertices(shifted, page, 0, 0, mesh, anchor, {}, vertices.AsView()) ==
          TerrainRenderStatus::MalformedPage);
    CHECK(TryPrepareTerrainPatchVertices(layout,
                                         page,
                                         0,
                                         0,
                                         mesh,
                                         { .Sample = {32 + 20000, -16} },
                                         {},
                                         vertices.AsView()) == TerrainRenderStatus::CoordinateOutOfRange);
    CHECK(TryPrepareTerrainPatchVertices(layout,
                                         page,
                                         0,
                                         0,
                                         mesh,
                                         { .Sample = {32, -16}, .HeightMetres = 40000 },
                                         {},
                                         vertices.AsView()) == TerrainRenderStatus::CoordinateOutOfRange);
    requireUnchanged();
    REQUIRE(TryPrepareTerrainPatchVertices(layout, page, 1, 1, mesh, anchor, {}, vertices.AsView()) ==
            TerrainRenderStatus::Success);
    // Page 1 starts at global column 40; patch column 1 adds 4 and vertex 4 adds 4: (48 - 32) samples of 2 m.
    CHECK(vertices[4].PositionAnchor.X == 32);
}

TEST_CASE("Anchor-relative camera positions keep sub-millimetre offsets at 50 km", "[terrain][t2]")
{
    content_terrain::TerrainRevisionLayout layout;
    layout.PagesX = 1;
    layout.PagesZ = 1;
    layout.CellsPerPage = 32;
    layout.SpacingMetres = 1;
    const TerrainRenderAnchor anchor{ .Sample = {49152, -49152}, .HeightMetres = 1500 };
    math::Vector3 eye;
    REQUIRE(TryGetTerrainAnchorPosition(layout, anchor, {50000.25, 1502.5, -49999.75}, eye) ==
            TerrainRenderStatus::Success);
    CHECK(eye == math::Vector3{848.25F, 2.5F, -847.75F});
    const math::Vector3 sentinel{1, 2, 3};
    eye = sentinel;
    CHECK(TryGetTerrainAnchorPosition(layout, anchor, {200000, 0, 0}, eye) ==
          TerrainRenderStatus::CoordinateOutOfRange);
    CHECK(TryGetTerrainAnchorPosition(layout, anchor, {math::Sqrt(-1.0), 0, 0}, eye) ==
          TerrainRenderStatus::InvalidArgument);
    CHECK(eye == sentinel);
}

TEST_CASE("Grid anchor selection and binary64 view construction validate inputs and preserve outputs", "[terrain][t2]")
{
    content_terrain::TerrainRevisionLayout layout;
    layout.PagesX = 1;
    layout.PagesZ = 1;
    layout.CellsPerPage = 32;
    layout.SpacingMetres = 1;
    const TerrainRenderAnchor anchor{ .Sample = {20000, 0}, .HeightMetres = 0 };
    math::Vector3 gridAnchor{7, 8, 9};
    REQUIRE(TryChooseTerrainGridAnchor(layout, anchor, {50000.25, 0.8, 10.0}, 32, gridAnchor) ==
            TerrainRenderStatus::Success);
    CHECK(gridAnchor == math::Vector3{30016, 0, 0});

    const math::Vector3 sentinel{1, 2, 3};
    gridAnchor = sentinel;
    CHECK(TryChooseTerrainGridAnchor(layout, anchor, {50000.25, 0.8, 10.0}, 0, gridAnchor) ==
          TerrainRenderStatus::InvalidArgument);
    CHECK(TryChooseTerrainGridAnchor(layout, anchor, {90000.0, 0.8, 10.0}, 32, gridAnchor) ==
          TerrainRenderStatus::CoordinateOutOfRange);
    CHECK(gridAnchor == sentinel);

    const TerrainCameraDescription validCamera
    {
        .EyeWorld = {50000.25, 0.8, 10.0},
        .TargetWorld = {50000.5, 0.4, 8.0},
        .UpHintWorld = {0, 1, 0},
        .VerticalFovRadians = GetMotionVerticalFovRadians(),
        .AspectRatio = static_cast<float64>(MOTION_VIEW_WIDTH) / MOTION_VIEW_HEIGHT,
        .NearPlaneMetres = MOTION_NEAR_METRES,
        .FarPlaneMetres = MOTION_FAR_METRES,
    };
    math::Matrix4 clip;
    REQUIRE(TryBuildTerrainAnchorToClip(layout, anchor, {29984, 0, 0}, validCamera, clip) ==
            TerrainRenderStatus::Success);
    CHECK(math::IsFinite(clip) == true);

    const math::Matrix4 matrixSentinel = math::Matrix4::Identity();
    clip = matrixSentinel;
    TerrainCameraDescription degenerate = validCamera;
    degenerate.TargetWorld = degenerate.EyeWorld;
    CHECK(TryBuildTerrainAnchorToClip(layout, anchor, {29984, 0, 0}, degenerate, clip) ==
          TerrainRenderStatus::InvalidArgument);
    CHECK(clip == matrixSentinel);
    CHECK(TryBuildTerrainAnchorToClip(layout, { .Sample = {0, 0} }, {}, validCamera, clip) ==
          TerrainRenderStatus::CoordinateOutOfRange);
    CHECK(clip == matrixSentinel);
}

TEST_CASE("T2 motion-precision CPU control compares representations and verifies anchor invariants",
          "[terrain][t2][motion]")
{
    MotionTerrainFixture nearFixture;
    MotionTerrainFixture farFixture;
    REQUIRE(TryBuildMotionTerrainFixture(false, nearFixture) == true);
    REQUIRE(TryBuildMotionTerrainFixture(true, farFixture) == true);
    CHECK(farFixture.Cooking.MaximumTerrainHeightLossMetres > 0);
    CHECK(farFixture.Cooking.MaximumTerrainHeightLossMetres <=
          static_cast<float64>(MOTION_HEIGHT_QUANTUM_METRES) * 0.5 + 1e-6);

    MotionMarkerMesh nearInstanced;
    MotionMarkerMesh farInstanced;
    MotionMarkerMesh farBaked;
    BuildMotionMarkerMesh(nearFixture.EdgeXMetres, false, nearInstanced, nearFixture.Cooking);
    BuildMotionMarkerMesh(farFixture.EdgeXMetres, false, farInstanced, farFixture.Cooking);
    BuildMotionMarkerMesh(farFixture.EdgeXMetres, true, farBaked, farFixture.Cooking);
    // Baking the 50 km offset into binary32 loses the 1 mm sub-ULP detail; local instanced vertices retain it.
    CHECK(farFixture.Cooking.InstancedMarkerVertexLossMetres < 1e-7);
    CHECK(farFixture.Cooking.BakedMarkerVertexLossMetres > 0.0005);

    constexpr uint32 HALF_STEPS = 50;
    Array<MotionCameraStep> nearSteps;
    Array<MotionCameraStep> farSteps;
    Array<MotionCameraStep> farBakedSteps;
    REQUIRE(TryBuildMotionCameraPass(nearFixture, nearInstanced, HALF_STEPS, nearSteps) == true);
    REQUIRE(TryBuildMotionCameraPass(farFixture, farInstanced, HALF_STEPS, farSteps) == true);
    REQUIRE(TryBuildMotionCameraPass(farFixture, farBaked, HALF_STEPS, farBakedSteps) == true);

    // Near-zero control.
    const MotionPassSummary nearOrdinary = EvaluateMotionCpuControl(nearFixture,
                                                                    { .Sample = {0, 0} },
                                                                    MotionTransformMode::OrdinaryFloat32,
                                                                    MOTION_GRID_ANCHOR_SPACING_METRES,
                                                                    nearSteps.AsView());
    CHECK(nearOrdinary.BoundaryCrossings == 2);
    CHECK(nearOrdinary.HeldIntervals == 0);
    CHECK(nearOrdinary.MaxStepErrorContinuousPixels < 0.005);

    // Around 50 km with tile-local anchor (16 m offset): both ordinary float32 and checked float64 meet 0.05 px.
    const TerrainRenderAnchor tileLocalAnchor = GetMotionBoundaryAnchor(true, false);
    const MotionPassSummary farTileLocalOrdinary = EvaluateMotionCpuControl(farFixture,
                                                                            tileLocalAnchor,
                                                                            MotionTransformMode::OrdinaryFloat32,
                                                                            MOTION_GRID_ANCHOR_SPACING_METRES,
                                                                            farSteps.AsView());
    const MotionPassSummary farTileLocalFloat64 = EvaluateMotionCpuControl(farFixture,
                                                                           tileLocalAnchor,
                                                                           MotionTransformMode::CheckedFloat64View,
                                                                           MOTION_GRID_ANCHOR_SPACING_METRES,
                                                                           farSteps.AsView());
    CHECK(farTileLocalOrdinary.HeldIntervals == 0);
    CHECK(farTileLocalOrdinary.MaxStepErrorContinuousPixels < MOTION_CPU_STEP_TOLERANCE_PIXELS);
    CHECK(farTileLocalFloat64.HeldIntervals == 0);
    CHECK(farTileLocalFloat64.MaxStepErrorContinuousPixels < MOTION_CPU_STEP_TOLERANCE_PIXELS);

    // Around 50 km with a large anchor offset still admitted by MAX_TERRAIN_ANCHOR_OFFSET_METRES (30,000 m):
    // ordinary float32 and CPU float64 view matrix alone both fail badly, while mesh-space grid anchor subtraction
    // before GPU rotation recovers subpixel motion.
    const TerrainRenderAnchor largeOffsetAnchor{ .Sample = {MOTION_LARGE_OFFSET_ANCHOR_SAMPLE_X, 0} };
    const MotionPassSummary farLargeOrdinary = EvaluateMotionCpuControl(farFixture,
                                                                        largeOffsetAnchor,
                                                                        MotionTransformMode::OrdinaryFloat32,
                                                                        MOTION_GRID_ANCHOR_SPACING_METRES,
                                                                        farSteps.AsView());
    const MotionPassSummary farLargeFloat64 = EvaluateMotionCpuControl(farFixture,
                                                                       largeOffsetAnchor,
                                                                       MotionTransformMode::CheckedFloat64View,
                                                                       MOTION_GRID_ANCHOR_SPACING_METRES,
                                                                       farSteps.AsView());
    const MotionPassSummary farLargeGridAnchor = EvaluateMotionCpuControl(farFixture,
                                                                          largeOffsetAnchor,
                                                                          MotionTransformMode::MeshGridAnchorFloat64,
                                                                          MOTION_GRID_ANCHOR_SPACING_METRES,
                                                                          farSteps.AsView());
    CHECK(farLargeOrdinary.MaxStepErrorContinuousPixels > 1.0);
    CHECK(farLargeFloat64.MaxStepErrorContinuousPixels > 1.0);
    CHECK(farLargeGridAnchor.HeldIntervals == 0);
    CHECK(farLargeGridAnchor.MaxStepErrorContinuousPixels < MOTION_CPU_STEP_TOLERANCE_PIXELS);

    // Small marker mesh at 50 km: ordinary float32 WorldToClip * M jitters (> 1 px) for both instanced and baked;
    // subtracting in the matching coordinate frame before rotation/narrowing recovers < 0.05 px motion.
    const MotionPassSummary instancedUnanchored = EvaluateMarkerCpuControl(farInstanced, 0, false, farSteps.AsView());
    const MotionPassSummary instancedSubtracted = EvaluateMarkerCpuControl(farInstanced, 0, true, farSteps.AsView());
    const MotionPassSummary bakedUnanchored = EvaluateMarkerCpuControl(farBaked, 0, false, farBakedSteps.AsView());
    const MotionPassSummary bakedGridAnchor = EvaluateMarkerCpuControl(farBaked, 49984, true, farBakedSteps.AsView());
    CHECK(instancedUnanchored.MaxStepErrorContinuousPixels > 1.0);
    CHECK(instancedSubtracted.HeldIntervals == 0);
    CHECK(instancedSubtracted.MaxStepErrorContinuousPixels < MOTION_CPU_STEP_TOLERANCE_PIXELS);
    CHECK(bakedUnanchored.MaxStepErrorContinuousPixels > 1.0);
    CHECK(bakedGridAnchor.HeldIntervals == 0);
    CHECK(bakedGridAnchor.MaxStepErrorContinuousPixels < MOTION_CPU_STEP_TOLERANCE_PIXELS);

    // Moving the render anchor across the boundary keeps addresses, UV phase, normals, seams and CPU collision fixed.
    MotionInvariantReport invariants;
    REQUIRE(TryVerifyMotionAnchorInvariants(farFixture,
                                            GetMotionBoundaryAnchor(true, false),
                                            GetMotionBoundaryAnchor(true, true),
                                            invariants) == true);
    CHECK(invariants.AreAddressesFixed == true);
    CHECK(invariants.IsMaterialPhaseFixed == true);
    CHECK(invariants.AreNormalsFixed == true);
    CHECK(invariants.IsSharedEdgeBitIdentical == true);
    CHECK(invariants.AreCollisionSamplesFixed == true);
    CHECK(invariants.SharedEdgeVerticesChecked == MOTION_PAGE_CELLS + 1);
    CHECK(invariants.CollisionQueriesChecked == 5);
}
