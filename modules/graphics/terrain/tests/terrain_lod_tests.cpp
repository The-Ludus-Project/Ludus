#include "terrain_test_fixtures.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/terrain/terrain_lod.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using namespace ludus::graphics::terrain;
using namespace ludus::graphics::terrain::testing;
namespace content_terrain = ludus::content::terrain;
namespace math = ludus::foundation::math;

namespace
{
constexpr uint32 CELLS = 4;
constexpr uint32 SAMPLES = CELLS + 1;
constexpr usize PATCH_COUNT = 9;
constexpr usize CENTRE = 4;
constexpr usize EDGE_COUNT = 4;
constexpr usize TRIANGLE_INDICES = 3;
constexpr usize VERTICES = usize{SAMPLES} * SAMPLES;
constexpr usize EDGES = VERTICES * VERTICES;
constexpr uint32 GRID_WIDTH = 3;

TerrainLodPatch MakeFlatPatch()
{
    TerrainLodPatch patch;
    patch.Cells = CELLS;
    patch.BoundsAnchor = {{0, 0, 0}, {4, 2, 4}};
    return patch;
}

struct CameraPose final
{
    float32 DistanceMetres;
    float32 VerticalRadians = 1;
};

math::Matrix4 MakeCamera(CameraPose pose)
{
    math::Matrix4 view;
    math::Matrix4 projection;
    REQUIRE(math::TryLookAt({2, 1, 4 + pose.DistanceMetres}, {2, 1, 2}, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(pose.VerticalRadians, 1, 0.1F, 1000, projection) == math::MathStatus::Success);
    return projection * view;
}

TerrainLodDraw FindDraw(const TerrainLodHierarchy& hierarchy, usize index)
{
    for (const TerrainLodDraw& draw : hierarchy.GetDraws())
    {
        if (draw.Patch == index)
        {
            return draw;
        }
    }
    FAIL("Expected visible terrain patch");
    return {};
}

void CheckPattern(const TerrainLodHierarchy& hierarchy, const TerrainLodDraw& draw)
{
    const BorrowedView<const uint16> indices = hierarchy.GetIndices();
    REQUIRE(draw.FirstIndex + draw.IndexCount <= indices.GetSize());
    REQUIRE(draw.IndexCount % TRIANGLE_INDICES == 0);
    StaticArray<int32, EDGES> edges{};
    int32 twiceArea = 0;
    for (usize i = draw.FirstIndex; i < draw.FirstIndex + draw.IndexCount; i += TRIANGLE_INDICES)
    {
        int32 triangleArea = 0;
        for (usize corner = 0; corner < TRIANGLE_INDICES; ++corner)
        {
            const usize a = indices[i + corner];
            const usize b = indices[i + (corner + 1) % TRIANGLE_INDICES];
            REQUIRE(a < VERTICES);
            REQUIRE(b < VERTICES);
            REQUIRE(++edges[a * VERTICES + b] == 1);
            triangleArea +=
                static_cast<int32>((a / SAMPLES) * (b % SAMPLES)) - static_cast<int32>((b / SAMPLES) * (a % SAMPLES));
        }
        REQUIRE(triangleArea > 0);
        twiceArea += triangleArea;
    }
    CHECK(twiceArea == 2 * CELLS * CELLS);
    // Opposite interior edges must cancel exactly. The residual directed boundary
    // must consist only of the expected coarse or fine segments on each side.
    const auto remove = [&](uint32 edge) {
        const usize start = edge == TERRAIN_STITCH_SOUTH  ? usize{CELLS} * SAMPLES
                            : edge == TERRAIN_STITCH_EAST ? CELLS
                                                          : 0;
        const usize step = edge == TERRAIN_STITCH_WEST || edge == TERRAIN_STITCH_EAST ? SAMPLES : 1;
        const usize stride = (draw.StitchMask & edge) != 0 ? 2 : 1;
        for (usize i = 0; i < CELLS; i += stride)
        {
            const usize a = start + i * step;
            const usize b = a + stride * step;
            if (edge == TERRAIN_STITCH_NORTH || edge == TERRAIN_STITCH_EAST)
            {
                --edges[b * VERTICES + a];
            }
            else
            {
                --edges[a * VERTICES + b];
            }
        }
    };
    remove(TERRAIN_STITCH_NORTH);
    remove(TERRAIN_STITCH_WEST);
    remove(TERRAIN_STITCH_EAST);
    remove(TERRAIN_STITCH_SOUTH);
    for (usize a = 0; a < VERTICES; ++a)
    {
        for (usize b = a + 1; b < VERTICES; ++b)
        {
            REQUIRE(edges[a * VERTICES + b] == edges[b * VERTICES + a]);
        }
    }
}
} // namespace

TEST_CASE("Resident terrain covers every 2:1 edge and corner mask exactly once", "[terrain][t3]")
{
    constexpr StaticArray<usize, EDGE_COUNT> NEIGHBOURS{1, 7, 3, 5};
    for (uint32 mask = 0; mask < TERRAIN_STITCH_PATTERNS; ++mask)
    {
        CAPTURE(mask);
        StaticArray<TerrainLodPatch, PATCH_COUNT> patches{};
        for (TerrainLodPatch& patch : patches)
        {
            patch = MakeFlatPatch();
            patch.ErrorsMetres[1] = 1;
            patch.ErrorsMetres[2] = 1;
        }
        for (uint32 edge = 0; edge < EDGE_COUNT; ++edge)
        {
            if ((mask & (1U << edge)) != 0)
            {
                patches[NEIGHBOURS[edge]].ErrorsMetres[1] = 0;
            }
        }
        TerrainLodHierarchy hierarchy;
        REQUIRE(hierarchy.TryBuild(GRID_WIDTH, patches) == TerrainRenderStatus::Success);
        REQUIRE(hierarchy.TrySelect(MakeCamera({10}), { .HeightPixels = 500 }) == TerrainRenderStatus::Success);
        const TerrainLodDraw centre = FindDraw(hierarchy, CENTRE);
        REQUIRE(centre.Stride == 1);
        REQUIRE(centre.StitchMask == mask);
        CheckPattern(hierarchy, centre);
    }
}

TEST_CASE("Terrain stitch error catches an interior edge intersection on a decoded page", "[terrain][t3]")
{
    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.RecipeVersion = 1;
    layout.FirstPage = {0, 0};
    layout.PagesX = 1;
    layout.PagesZ = 2;
    layout.CellsPerPage = CELLS;
    layout.Codec =
    {
        .Encoding = content_terrain::TerrainHeightEncoding::Unsigned16,
        .OriginMetres = 0,
        .QuantumMetres = 0.25F,
    };
    constexpr usize FIELD_SAMPLES = usize{SAMPLES} * (2 * CELLS + 1);
    StaticArray<float32, FIELD_SAMPLES> heights{};
    heights[(CELLS + 1) * SAMPLES + 2] = 8.04F;
    CookedFixture fixture;
    REQUIRE(TryCookField(layout, heights, fixture) == true);
    constexpr usize TWO_PATCHES = 2;
    StaticArray<TerrainLodPatch, TWO_PATCHES> pair{};
    TerrainLodPatch previous;
    for (usize reload = 0; reload < 2; ++reload)
    {
        content_terrain::TerrainPage page;
        StaticArray<TerrainVertex, VERTICES> neighbour{};
        REQUIRE(TryReadFixturePage(fixture, 0, page) == true);
        REQUIRE(TryPrepareTerrainPatchVertices(layout, page, 0, 0, { .CellsPerPatch = CELLS }, {}, {}, neighbour) ==
                TerrainRenderStatus::Success);
        REQUIRE(TryMeasureTerrainLodPatch(CELLS, neighbour, page.GetRecord().MaximumErrorMetres, pair[0]) ==
                TerrainRenderStatus::Success);
        REQUIRE(TryReadFixturePage(fixture, 1, page) == true);
        StaticArray<TerrainVertex, VERTICES> vertices{};
        REQUIRE(TryPrepareTerrainPatchVertices(layout, page, 0, 0, { .CellsPerPatch = CELLS }, {}, {}, vertices) ==
                TerrainRenderStatus::Success);
        TerrainLodPatch& measured = pair[1];
        REQUIRE(TryMeasureTerrainLodPatch(CELLS, vertices, page.GetRecord().MaximumErrorMetres, measured) ==
                TerrainRenderStatus::Success);
        // North stitching removes (1,0) at height zero. All original vertices
        // still agree, but the retained edge (0,0) to (2,1) crosses x=1 at
        // z=1/2. The canonical edge (1,0) to (1,1) is flat at that point.
        const float64 retained = 0.5 * (static_cast<float64>(vertices[0].PositionAnchor.Y) +
                                        static_cast<float64>(vertices[SAMPLES + 2].PositionAnchor.Y));
        const float64 fine = 0.5 * (static_cast<float64>(vertices[1].PositionAnchor.Y) +
                                    static_cast<float64>(vertices[SAMPLES + 1].PositionAnchor.Y));
        CHECK(retained - fine == 4);
        CHECK(measured.ErrorsMetres[0] >= retained - fine + static_cast<float64>(page.GetRecord().MaximumErrorMetres));
        CHECK(measured.ErrorsMetres[0] < 4.1);
        CHECK(measured.ErrorsMetres[1] >= 8);
        CHECK(measured.ErrorsMetres[2] >= measured.ErrorsMetres[1]);
        if (reload != 0)
        {
            CHECK(measured.ErrorsMetres[2] == previous.ErrorsMetres[2]);
        }
        previous = measured;
        TerrainLodHierarchy hierarchy;
        REQUIRE(hierarchy.TryBuild(1, pair) == TerrainRenderStatus::Success);
        const TerrainLodView view{ .HeightPixels = 10, .RefinePixels = 2.5, .MaximumErrorMetres = 4.1 };
        for (const float32 distance : {20.0F, 24.0F, 28.0F})
        {
            REQUIRE(hierarchy.TrySelect(MakeCamera({distance}), view) == TerrainRenderStatus::Success);
            CHECK(FindDraw(hierarchy, 0).Stride == 2);
            CHECK(FindDraw(hierarchy, 1).StitchMask == TERRAIN_STITCH_NORTH);
            CHECK(hierarchy.GetStatistics().ErrorPixels <= view.RefinePixels);
            CHECK(hierarchy.GetStatistics().ErrorMetres >= retained - fine);
            CHECK(hierarchy.GetStatistics().ErrorMetres <= view.MaximumErrorMetres);
        }
    }
}

TEST_CASE("Terrain projected ridge error uses viewport, field of view, depth and hysteresis", "[terrain][t3]")
{
    TerrainLodPatch ridge = MakeFlatPatch();
    ridge.ErrorsMetres[1] = 1;
    ridge.ErrorsMetres[2] = 1;
    TerrainLodHierarchy hierarchy;
    REQUIRE(hierarchy.TryBuild(1, {&ridge, 1}) == TerrainRenderStatus::Success);
    const auto select = [&](float32 distance, float32 angle, uint32 pixels) {
        REQUIRE(hierarchy.TrySelect(MakeCamera({distance, angle}), { .HeightPixels = pixels }) ==
                TerrainRenderStatus::Success);
        return FindDraw(hierarchy, 0).Stride;
    };
    CHECK(select(100, 1, 100) == 4);
    CHECK(select(100, 1, 160) == 4);
    CHECK(select(100, 1, 300) == 1);
    CHECK(select(100, 1, 160) == 1);
    CHECK(select(100, 1, 100) == 4);
    CHECK(select(100, 0.4F, 100) == 1);
    CHECK(select(100, 1, 100) == 4);
    CHECK(select(10, 1, 100) == 1);
    const math::Matrix4 nearView = MakeCamera({10});
    REQUIRE(hierarchy.TrySelect(nearView, { .HeightPixels = 300, .MaximumRefinements = 0 }) ==
            TerrainRenderStatus::Success);
    CHECK(FindDraw(hierarchy, 0).Stride == 4);
    CHECK(hierarchy.GetStatistics().IsBudgetLimited == true);
    CHECK(hierarchy.GetStatistics().ErrorPixels > 2);
    CHECK(hierarchy.TrySelect(nearView, { .HeightPixels = 300, .MaximumErrorMetres = 0.5, .MaximumRefinements = 0 }) ==
          TerrainRenderStatus::CapacityExceeded);
    CHECK(FindDraw(hierarchy, 0).Stride == 4);
    CHECK(hierarchy.GetStatistics().IsBudgetLimited == true);
    CHECK(hierarchy.TrySelect(nearView, {}) == TerrainRenderStatus::InvalidArgument);
    CHECK(FindDraw(hierarchy, 0).Stride == 4);
}

TEST_CASE("Terrain holes pin the finest ring and rejected budgets preserve the cut", "[terrain][t3]")
{
    constexpr usize PATCHES = 7;
    constexpr usize OPENING = 3;
    constexpr usize MASK_BYTES = PATCHES * CELLS * CELLS;
    StaticArray<TerrainLodPatch, PATCHES> patches{};
    for (TerrainLodPatch& patch : patches)
    {
        patch = MakeFlatPatch();
    }
    StaticArray<uint8, MASK_BYTES> holes{};
    holes[OPENING * CELLS * CELLS] = 1;
    TerrainLodHierarchy hierarchy;
    REQUIRE(hierarchy.TryBuild(PATCHES, patches, holes) == TerrainRenderStatus::Success);
    const math::Matrix4 camera = MakeCamera({100});
    REQUIRE(hierarchy.TrySelect(camera, { .HeightPixels = 100 }) == TerrainRenderStatus::Success);
    const TerrainLodDraw opening = FindDraw(hierarchy, OPENING);
    CHECK(opening.StitchMask == 0);
    CHECK(opening.IndexCount == (usize{CELLS} * CELLS - 1) * 2 * TRIANGLE_INDICES);
    for (usize i = 0; i < opening.IndexCount; ++i)
    {
        CHECK(hierarchy.GetIndices()[opening.FirstIndex + i] != 0);
    }
    CHECK(FindDraw(hierarchy, OPENING - 1).Stride == 1);
    CHECK(FindDraw(hierarchy, OPENING + 1).Stride == 1);
    CHECK(FindDraw(hierarchy, OPENING - 2).Stride == 2);
    CHECK(FindDraw(hierarchy, OPENING + 2).Stride == 2);
    CHECK(FindDraw(hierarchy, 0).Stride == 4);
    const usize triangles = hierarchy.GetStatistics().Triangles;
    CHECK(hierarchy.TrySelect(camera, { .HeightPixels = 100, .MaximumRefinements = 0 }) ==
          TerrainRenderStatus::CapacityExceeded);
    CHECK(hierarchy.GetStatistics().Triangles == triangles);
    holes[0] = 2;
    CHECK(hierarchy.TryBuild(PATCHES, patches, holes) == TerrainRenderStatus::InvalidArgument);
    CHECK(hierarchy.GetStatistics().Triangles == triangles);
}

TEST_CASE("Terrain view pruning skips offscreen branches before balancing", "[terrain][t3]")
{
    constexpr usize PATCHES = 64;
    StaticArray<TerrainLodPatch, PATCHES> patches{};
    for (usize i = 0; i < PATCHES; ++i)
    {
        patches[i] = MakeFlatPatch();
        patches[i].BoundsAnchor.Min.X += static_cast<float32>(i) * 20;
        patches[i].BoundsAnchor.Max.X += static_cast<float32>(i) * 20;
    }
    TerrainLodHierarchy hierarchy;
    REQUIRE(hierarchy.TryBuild(PATCHES, patches) == TerrainRenderStatus::Success);
    REQUIRE(hierarchy.TrySelect(MakeCamera({10}), { .HeightPixels = 100 }) == TerrainRenderStatus::Success);
    CHECK(hierarchy.GetDraws().GetSize() == 1);
    CHECK(hierarchy.GetStatistics().VisitedNodes == 13);
    CHECK(hierarchy.GetStatistics().NeighbourChecks == 1);
}

TEST_CASE("Changing interior relief leaves the quantized 2:1 ridge fixed across the camera sweep", "[terrain][t3]")
{
    constexpr uint32 PAGE_CELLS = 8;
    constexpr usize ROW = PAGE_CELLS + 1;
    constexpr usize PAGES = 2;
    constexpr usize COLUMNS = PAGE_CELLS * PAGES + 1;
    constexpr usize PATCH_VERTICES = ROW * ROW;
    constexpr usize FIELD_VERTICES = COLUMNS * ROW;
    constexpr usize CAMERA_COUNT = 3;
    constexpr StaticArray<float32, CAMERA_COUNT> DISTANCES{35, 50, 65};
    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.RecipeVersion = 1;
    layout.FirstPage = {-1, -1};
    layout.PagesX = PAGES;
    layout.PagesZ = 1;
    layout.CellsPerPage = PAGE_CELLS;
    layout.Codec =
    {
        .Encoding = content_terrain::TerrainHeightEncoding::Unsigned16,
        .OriginMetres = 0,
        .QuantumMetres = 0.125F,
    };
    StaticArray<float32, FIELD_VERTICES> heights{};
    for (usize z = 0; z < ROW; ++z)
    {
        for (usize x = 0; x < COLUMNS; ++x)
        {
            heights[z * COLUMNS + x] = static_cast<float32>(math::Min(z, PAGE_CELLS - z)) * 0.5F + 0.03F;
        }
    }
    StaticArray<math::Vector3, ROW> retained{};
    for (usize revision = 0; revision < 2; ++revision)
    {
        heights[3 * COLUMNS + 3] = revision == 0 ? 8.04F : 13.03F;
        ++layout.Revision;
        CookedFixture fixture;
        REQUIRE(TryCookField(layout, heights, fixture) == true);
        StaticArray<StaticArray<TerrainVertex, PATCH_VERTICES>, PAGES> vertices{};
        StaticArray<TerrainLodPatch, PAGES> patches{};
        for (usize i = 0; i < PAGES; ++i)
        {
            content_terrain::TerrainPage page;
            REQUIRE(TryReadFixturePage(fixture, i, page) == true);
            REQUIRE(TryPrepareTerrainPatchVertices(layout,
                                                   page,
                                                   0,
                                                   0,
                                                   { .CellsPerPatch = PAGE_CELLS },
                                                   {},
                                                   {},
                                                   vertices[i]) == TerrainRenderStatus::Success);
            REQUIRE(
                TryMeasureTerrainLodPatch(PAGE_CELLS, vertices[i], page.GetRecord().MaximumErrorMetres, patches[i]) ==
                TerrainRenderStatus::Success);
        }
        // Removing the isolated spike on the left has a higher cost than the broad
        // piecewise-linear ridge on the right for the same footprint.
        CHECK(patches[0].ErrorsMetres[1] > 6);
        CHECK(patches[1].ErrorsMetres[1] < 0.1);
        TerrainLodHierarchy hierarchy;
        REQUIRE(hierarchy.TryBuild(PAGES, patches) == TerrainRenderStatus::Success);
        for (const float32 distance : DISTANCES)
        {
            const math::Matrix4 camera = MakeCamera({distance});
            REQUIRE(hierarchy.TrySelect(camera, { .HeightPixels = 100, .MaximumErrorMetres = 0.5 }) ==
                    TerrainRenderStatus::Success);
            REQUIRE(FindDraw(hierarchy, 0).StitchMask == TERRAIN_STITCH_EAST);
            REQUIRE(FindDraw(hierarchy, 1).Stride == 2);
            CHECK(hierarchy.GetStatistics().ErrorMetres <= 0.5);
            for (usize z = 0; z < ROW; z += 2)
            {
                const math::Vector3 first = vertices[0][z * ROW + PAGE_CELLS].PositionAnchor;
                const math::Vector3 second = vertices[1][z * ROW].PositionAnchor;
                if (revision == 0)
                {
                    retained[z] = first;
                }
                CHECK(first == retained[z]);
                CHECK(first == second);
                const auto project = [&](math::Vector3 point) {
                    return camera * math::Vector4{point.X, point.Y, point.Z, 1};
                };
                CHECK(project(retained[z]) == project(second));
            }
        }
    }
}

TEST_CASE("Cooked ridge and broad control meet the measured cut or report the budget miss", "[terrain][t3]")
{
    constexpr uint32 SIDE = 8;
    constexpr usize ROW = SIDE + 1;
    constexpr usize WIDTH = 2 * SIDE + 1;
    constexpr usize COUNT = 2;
    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.RecipeVersion = 1;
    layout.PagesX = COUNT;
    layout.PagesZ = 1;
    layout.CellsPerPage = SIDE;
    layout.Codec.QuantumMetres = 0.125F;
    StaticArray<float32, ROW * WIDTH> heights{};
    // The left patch is zero on the entire boundary. A tent of the same
    // height on the right is exactly linear between retained x=0,4,8.
    heights[3 * WIDTH + 3] = 4.03F;
    for (usize z = 0; z < ROW; ++z)
    {
        for (usize x = 0; x < ROW; ++x)
        {
            heights[z * WIDTH + SIDE + x] = static_cast<float32>(math::Min(x, SIDE - x));
        }
    }
    CookedFixture fixture;
    REQUIRE(TryCookField(layout, heights, fixture) == true);
    StaticArray<TerrainLodPatch, COUNT> patches{};
    for (usize i = 0; i < COUNT; ++i)
    {
        content_terrain::TerrainPage page;
        REQUIRE(TryReadFixturePage(fixture, i, page) == true);
        StaticArray<TerrainVertex, ROW * ROW> vertices{};
        REQUIRE(TryPrepareTerrainPatchVertices(layout, page, 0, 0, { .CellsPerPatch = SIDE }, {}, {}, vertices) ==
                TerrainRenderStatus::Success);
        REQUIRE(TryMeasureTerrainLodPatch(SIDE, vertices, page.GetRecord().MaximumErrorMetres, patches[i]) ==
                TerrainRenderStatus::Success);
        // Independent overlay: every retained stride-two triangle on the left is flat.
        // On the right no stride-two triangle crosses the tent crease, even when
        // stitched. The coarsest control again has a flat retained surface.
        CHECK(patches[i].ErrorsMetres[3] >= 4);
        CHECK(patches[i].ErrorsMetres[3] < 4.04);
    }
    CHECK(patches[0].ErrorsMetres[1] >= 4.03);
    CHECK(patches[1].ErrorsMetres[1] < 0.001);
    TerrainLodHierarchy hierarchy;
    REQUIRE(hierarchy.TryBuild(COUNT, patches) == TerrainRenderStatus::Success);
    // At this depth the same cooked peak straddles the 1–2 pixel band.
    const auto select = [&](uint32 pixels, float32 angle) {
        REQUIRE(hierarchy.TrySelect(MakeCamera({64, angle}),
                                    {
                                        .HeightPixels = pixels,
                                    }) == TerrainRenderStatus::Success);
        const TerrainLodDraw ridge = FindDraw(hierarchy, 0);
        const TerrainLodDraw control = FindDraw(hierarchy, 1);
        CHECK(ridge.Stride <= 2 * control.Stride);
        CHECK(control.Stride <= 2 * ridge.Stride);
        return ridge.Stride;
    };
    CHECK(select(12, 1) == 8);
    CHECK(select(24, 1) == 8);
    CHECK(select(40, 1) == 1);
    CHECK(select(24, 1) == 1);
    CHECK(select(12, 1) == 8);
    CHECK(select(24, 0.4F) == 1);

    // Double the offscreen subtree at each step. The visible pair and
    // projection stay fixed. One extra neighbour touches the rejected side.
    for (uint32 depth = 1; depth <= 7; ++depth)
    {
        const uint32 width = 1U << depth;
        Array<TerrainLodPatch> strip;
        REQUIRE(strip.TryResize(width, patches[1]) == true);
        strip[0] = patches[0];
        for (usize i = COUNT; i < width; ++i)
        {
            const float32 offset = 128 + static_cast<float32>(i * SIDE);
            strip[i].BoundsAnchor.Min.X += offset;
            strip[i].BoundsAnchor.Max.X += offset;
        }
        TerrainLodHierarchy expanded;
        REQUIRE(expanded.TryBuild(width, strip.AsView()) == TerrainRenderStatus::Success);
        REQUIRE(expanded.TrySelect(MakeCamera({64}), { .HeightPixels = 40 }) == TerrainRenderStatus::Success);
        CHECK(expanded.GetDraws().GetSize() == COUNT);
        CHECK(FindDraw(expanded, 0).StitchMask == TERRAIN_STITCH_EAST);
        CHECK(FindDraw(expanded, 1).Stride == 2);
        CHECK(expanded.GetStatistics().VisitedNodes == 2 * depth + 1);
        CHECK(expanded.GetStatistics().NeighbourChecks == (width == COUNT ? 4 : 6));
    }

    constexpr uint32 HEIGHT = 120;
    constexpr StaticArray<float32, COUNT> DISTANCES{32, 64};
    for (const float32 distance : DISTANCES)
    {
        // Horizontal sight line one metre above the flat control, looking along -Z.
        const math::Matrix4 camera = MakeCamera({distance});
        const TerrainLodView view{ .HeightPixels = HEIGHT, .MaximumErrorMetres = 0.04 };
        REQUIRE(hierarchy.TrySelect(camera, view) == TerrainRenderStatus::Success);
        CHECK(FindDraw(hierarchy, 0).Stride == 1);
        CHECK(FindDraw(hierarchy, 0).StitchMask == TERRAIN_STITCH_EAST);
        CHECK(FindDraw(hierarchy, 1).Stride == 2);
        CHECK(hierarchy.GetStatistics().ErrorMetres <= view.MaximumErrorMetres);
        CHECK(hierarchy.GetStatistics().ErrorPixels <= view.RefinePixels);
        const math::Vector4 peak = camera * math::Vector4{3, 4, 3, 1};
        const math::Vector4 base = camera * math::Vector4{3, 0, 3, 1};
        const float32 displacement = math::Abs(peak.Y / peak.W - base.Y / base.W) * HEIGHT * 0.5F;
        CHECK(static_cast<float64>(displacement) > view.RefinePixels);
        TerrainLodView limited{ .HeightPixels = HEIGHT, .MaximumRefinements = 2 };
        REQUIRE(hierarchy.TrySelect(camera, limited) == TerrainRenderStatus::Success);
        const TerrainLodStatistics achieved = hierarchy.GetStatistics();
        CHECK(achieved.IsBudgetLimited == true);
        CHECK(achieved.Refinements <= limited.MaximumRefinements);
        CHECK(achieved.ErrorPixels >= static_cast<float64>(displacement));
        CHECK(achieved.ErrorMetres >= 4);
        CHECK(FindDraw(hierarchy, 0).Stride == 4);
        CHECK(FindDraw(hierarchy, 1).Stride == 4);
        limited.MaximumErrorMetres = view.MaximumErrorMetres;
        CHECK(hierarchy.TrySelect(camera, limited) == TerrainRenderStatus::CapacityExceeded);
        CHECK(hierarchy.GetStatistics().ErrorPixels == achieved.ErrorPixels);
        CHECK(FindDraw(hierarchy, 0).Stride == 4);
    }
}
