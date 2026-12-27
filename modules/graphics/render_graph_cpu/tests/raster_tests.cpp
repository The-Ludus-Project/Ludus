#include "raster_fixture.hpp"

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <limits>

namespace
{
using namespace ludus::graphics::render_graph_cpu;
using namespace ludus::graphics::render_graph_cpu::tests;
using ludus::foundation::threading::JobStatus;
using ludus::foundation::threading::JobSystem;
namespace math = ludus::foundation::math;

constexpr CpuRasterState COUNT_STATE{ .DepthCompare = CpuDepthCompare::Always, .Blend = CpuBlendMode::Premultiplied };

/// Count the pixels whose first color component differs from a value.
[[nodiscard]] uint32 CountPixelsUnlike(const Array<float32>& colors, float32 value)
{
    uint32 count = 0;
    for (usize index = 0; index < colors.GetSize(); index += 4)
    {
        count += colors[index] == value ? 0U : 1U;
    }
    return count;
}

/// Add the two triangles of every cell of a vertex grid.
void AddGrid(Array<RasterVertex>& inoutVertices, const Array<RasterVertex>& grid, uint32 columnCount, uint32 rowCount)
{
    for (uint32 row = 0; row + 1 < rowCount; ++row)
    {
        for (uint32 column = 0; column + 1 < columnCount; ++column)
        {
            const RasterVertex& a = grid[usize{row} * columnCount + column];
            const RasterVertex& b = grid[usize{row} * columnCount + column + 1];
            const RasterVertex& c = grid[(usize{row} + 1) * columnCount + column];
            const RasterVertex& d = grid[(usize{row} + 1) * columnCount + column + 1];
            // Alternate the diagonal and the first vertex, so shared edges run both ways.
            if ((row + column) % 2 == 0)
            {
                AddTriangle(inoutVertices, {a, c, d});
                AddTriangle(inoutVertices, {d, b, a});
            }
            else
            {
                AddTriangle(inoutVertices, {b, a, c});
                AddTriangle(inoutVertices, {c, d, b});
            }
        }
    }
}
} // namespace

TEST_CASE("A rectangle covers its top and left pixel centers only", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(8, 8);
    Array<RasterVertex> vertices;
    AddRectangle(vertices, fixture, {1.5F, 2.5F, 5.5F, 6.5F}, 0.25F, 7);
    fixture.SetVertices(vertices);
    const CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, 6);
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    const Array<float32> colors = fixture.ReadColors();
    const Array<float32> depths = fixture.ReadDepths();
    for (uint32 y = 0; y < 8; ++y)
    {
        for (uint32 x = 0; x < 8; ++x)
        {
            CAPTURE(x, y);
            const bool isInside = x >= 1 && x < 5 && y >= 2 && y < 6;
            const usize pixel = usize{y} * 8 + x;
            CHECK(depths[pixel] == (isInside == true ? 0.25F : 1.0F));
            CHECK(colors[pixel * 4 + 2] == (isInside == true ? 7.0F : 0.0F));
            if (isInside == true)
            {
                CHECK(math::Abs(colors[pixel * 4] - (static_cast<float32>(x) + 0.5F)) < 1.0e-5F);
                CHECK(math::Abs(colors[pixel * 4 + 1] - (static_cast<float32>(y) + 0.5F)) < 1.0e-5F);
                CHECK(colors[pixel * 4 + 3] == 1.0F);
            }
        }
    }
    CHECK(fixture.Report.PrimitiveCount == 2);
    CHECK(fixture.Report.FragmentCount == 16);
    CHECK(fixture.Report.CompletedPassCount == 1);
}

TEST_CASE("Triangles that share edges cover every pixel once", "[render-graph-cpu][raster]")
{
    constexpr uint32 EXTENT = 150;
    constexpr uint32 GRID = 41;
    RasterFixture fixture(EXTENT, EXTENT);
    TestRandom random;
    Array<RasterVertex> grid;
    for (uint32 row = 0; row < GRID; ++row)
    {
        for (uint32 column = 0; column < GRID; ++column)
        {
            const bool isBorder = row == 0 || column == 0 || row == GRID - 1 || column == GRID - 1;
            // A cell is four pixels wide. Inner vertices move by less than half of it, so no triangle folds over.
            const float32 jitter = isBorder == true ? 0.0F : 1.3F;
            const float32 x = static_cast<float32>(column) * 4 - 5 + random.GetFloat(-jitter, jitter);
            const float32 y = static_cast<float32>(row) * 4 - 5 + random.GetFloat(-jitter, jitter);
            REQUIRE(grid.TryAdd(fixture.MakeVertex(x, y, 0.5F, random.GetFloat(0.01F, 100))) == true);
        }
    }
    Array<RasterVertex> vertices;
    AddGrid(vertices, grid, GRID, GRID);
    fixture.SetVertices(vertices);
    CpuRasterDraw draw = fixture.MakeDraw(fixture.CountFragments, static_cast<uint32>(vertices.GetSize()));
    draw.State = COUNT_STATE;
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    CHECK(CountPixelsUnlike(fixture.ReadColors(), 1) == 0);
    CHECK(fixture.Report.FragmentCount == uint64{EXTENT} * EXTENT);
}

TEST_CASE("Clipped triangles keep shared edges closed", "[render-graph-cpu][raster]")
{
    constexpr uint32 EXTENT = 128;
    RasterFixture fixture(EXTENT, EXTENT);
    // A fan around an interior point whose outer vertices reach far past the guard band. Its center lies in view.
    SECTION("guard band")
    {
        TestRandom random;
        constexpr uint32 SPOKE_COUNT = 37;
        Array<RasterVertex> rim;
        for (uint32 spoke = 0; spoke < SPOKE_COUNT; ++spoke)
        {
            const float32 angle = 6.2831853F * static_cast<float32>(spoke) / static_cast<float32>(SPOKE_COUNT);
            const float32 radius = random.GetFloat(5.0e4F, 5.0e6F);
            REQUIRE(rim.TryAdd(fixture.MakeVertex(61.3F + radius * math::Cos(angle),
                                                  70.7F - radius * math::Sin(angle))) == true);
        }
        Array<RasterVertex> vertices;
        const RasterVertex center = fixture.MakeVertex(61.3F, 70.7F);
        for (uint32 spoke = 0; spoke < SPOKE_COUNT; ++spoke)
        {
            AddTriangle(vertices, {center, rim[spoke], rim[(spoke + 1) % SPOKE_COUNT]});
        }
        fixture.SetVertices(vertices);
        CpuRasterDraw draw = fixture.MakeDraw(fixture.CountFragments, static_cast<uint32>(vertices.GetSize()));
        draw.State = COUNT_STATE;
        REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
        CHECK(CountPixelsUnlike(fixture.ReadColors(), 1) == 0);
    }
    // A ground plane that runs from behind the camera to the horizon. The rows below the horizon are covered once.
    SECTION("near plane")
    {
        constexpr uint32 GRID = 17;
        Array<RasterVertex> grid;
        for (uint32 row = 0; row < GRID; ++row)
        {
            for (uint32 column = 0; column < GRID; ++column)
            {
                const float32 x = (static_cast<float32>(column) - 8) * 40;
                const float32 distance = 300 - static_cast<float32>(row) * 25;
                RasterVertex vertex{ .Position = {x, -1, distance - 0.1F, distance}, .Uv = {x, distance} };
                REQUIRE(grid.TryAdd(vertex) == true);
            }
        }
        Array<RasterVertex> vertices;
        AddGrid(vertices, grid, GRID, GRID);
        fixture.SetVertices(vertices);
        CpuRasterDraw draws[] = {fixture.MakeDraw(fixture.CountFragments, static_cast<uint32>(vertices.GetSize()))};
        draws[0].State = COUNT_STATE;
        REQUIRE(fixture.Run(draws) == CpuGraphStatus::Success);
        const Array<float32> counts = fixture.ReadColors();
        uint32 mismatchCount = 0;
        for (uint32 y = 0; y < EXTENT; ++y)
        {
            for (uint32 x = 0; x < EXTENT; ++x)
            {
                // The far edge projects to clip Y -1/300, inside row 64 but above its center.
                const float32 expected = y >= EXTENT / 2 ? 1.0F : 0.0F;
                mismatchCount += counts[(usize{y} * EXTENT + x) * 4] == expected ? 0U : 1U;
            }
        }
        CHECK(mismatchCount == 0);

        // Interpolation after clipping matches the intersection of the view ray with the plane.
        draws[0].FragmentOrNull = &fixture.ShowVaryings;
        draws[0].State = {};
        fixture.Color.WriteVersion = 2;
        fixture.Pass.Depth.WriteVersion = 2;
        REQUIRE(fixture.Run(draws) == CpuGraphStatus::Success);
        const Array<float32> varyings = fixture.ReadColors();
        const Array<float32> depths = fixture.ReadDepths();
        float32 maximumError = 0;
        for (uint32 y = EXTENT / 2; y < EXTENT; ++y)
        {
            for (uint32 x = 0; x < EXTENT; ++x)
            {
                const usize pixel = usize{y} * EXTENT + x;
                const float32 clipY = 1 - 2 * (static_cast<float32>(y) + 0.5F) / EXTENT;
                const float32 clipX = 2 * (static_cast<float32>(x) + 0.5F) / EXTENT - 1;
                const float32 distance = -1 / clipY;
                // Snapping moves an edge by up to 1/512 pixel, which scales with the distance on this plane.
                const float32 scale = 1 / (distance * distance);
                maximumError = math::Max(maximumError, math::Abs(varyings[pixel * 4 + 1] - distance) * scale);
                maximumError = math::Max(maximumError, math::Abs(varyings[pixel * 4] - clipX * distance) * scale);
                maximumError = math::Max(maximumError, math::Abs(depths[pixel] - (distance - 0.1F) / distance));
            }
        }
        CHECK(maximumError < 2.0e-4F);
    }
}

TEST_CASE("Attributes interpolate in perspective and flat values come from the first vertex",
          "[render-graph-cpu][raster]")
{
    constexpr uint32 EXTENT = 64;
    RasterFixture fixture(EXTENT, EXTENT);
    // A rectangle whose right side is four times farther away. U is linear on the surface, not on the screen.
    RasterVertex corners[] = {fixture.MakeVertex(0, 0, 0.25F, 1, 3),
                              fixture.MakeVertex(0, EXTENT, 0.25F, 1, 4),
                              fixture.MakeVertex(EXTENT, EXTENT, 0.75F, 4, 5),
                              fixture.MakeVertex(EXTENT, 0, 0.75F, 4, 6)};
    for (uint32 index = 0; index < 4; ++index)
    {
        corners[index].Uv[0] = index < 2 ? 0.0F : 1.0F;
        corners[index].Uv[1] = 0.1F;
    }
    Array<RasterVertex> vertices;
    AddTriangle(vertices, {corners[0], corners[1], corners[2]});
    AddTriangle(vertices, {corners[3], corners[0], corners[2]});
    fixture.SetVertices(vertices);
    CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, 6);
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    const Array<float32> colors = fixture.ReadColors();
    const Array<float32> depths = fixture.ReadDepths();
    uint32 mismatchCount = 0;
    for (uint32 y = 0; y < EXTENT; ++y)
    {
        for (uint32 x = 0; x < EXTENT; ++x)
        {
            const usize pixel = usize{y} * EXTENT + x;
            const float32 t = (static_cast<float32>(x) + 0.5F) / EXTENT;
            const float32 inverseW = (1 - t) + t / 4;
            // The shared diagonal passes through pixel centers and belongs to one of the triangles.
            const float32 identity = colors[pixel * 4 + 2];
            const bool isFlat = x == y ? identity == 3 || identity == 6 : identity == (y > x ? 3.0F : 6.0F);
            mismatchCount += isFlat == true ? 0U : 1U;
            mismatchCount += math::Abs(colors[pixel * 4] - t / 4 / inverseW) < 1.0e-6F ? 0U : 1U;
            // A constant attribute stays bit-exact.
            mismatchCount += colors[pixel * 4 + 1] == 0.1F ? 0U : 1U;
            mismatchCount += math::Abs(colors[pixel * 4 + 3] - inverseW) < 1.0e-6F ? 0U : 1U;
            // Depth is linear on the screen.
            mismatchCount += math::Abs(depths[pixel] - (0.25F + 0.5F * t)) < 1.0e-6F ? 0U : 1U;
        }
    }
    CHECK(mismatchCount == 0);

    draw.FragmentOrNull = &fixture.ShowPosition;
    fixture.Color.WriteVersion = 2;
    fixture.Pass.Depth.WriteVersion = 2;
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    const Array<float32> positions = fixture.ReadColors();
    const usize pixel = usize{9} * EXTENT + 17;
    CHECK(positions[pixel * 4] == 17.5F);
    CHECK(positions[pixel * 4 + 1] == 9.5F);
    CHECK(positions[pixel * 4 + 2] == depths[pixel]);
}

TEST_CASE("Depth ties follow the comparison and draw order", "[render-graph-cpu][raster]")
{
    struct Expectation final
    {
        CpuDepthCompare Compare;
        float32 ClearDepth;
        float32 Tie;     ///< Identity where equal depths meet: draws 1 then 2.
        float32 Overlap; ///< Identity where draw 2 lies behind draw 1.
    };
    const Expectation expected = GENERATE(Expectation{CpuDepthCompare::Less, 1, 1, 1},
                                          Expectation{CpuDepthCompare::LessEqual, 1, 2, 1},
                                          Expectation{CpuDepthCompare::Greater, 0, 1, 2},
                                          Expectation{CpuDepthCompare::GreaterEqual, 0, 2, 2},
                                          Expectation{CpuDepthCompare::Always, 1, 2, 2},
                                          Expectation{CpuDepthCompare::Never, 1, 0, 0},
                                          Expectation{CpuDepthCompare::Equal, 0.5F, 2, 1});
    CAPTURE(static_cast<uint32>(expected.Compare));
    RasterFixture fixture(16, 8);
    Array<RasterVertex> vertices;
    AddRectangle(vertices, fixture, {0, 0, 16, 8}, 0.5F, 1);
    AddRectangle(vertices, fixture, {0, 0, 8, 8}, 0.5F, 2);
    AddRectangle(vertices, fixture, {8, 0, 16, 8}, 0.75F, 2);
    fixture.SetVertices(vertices);
    fixture.Pass.Depth.ClearDepth = expected.ClearDepth;
    const bool isOneDraw = GENERATE(true, false);
    CpuRasterDraw draws[] = {fixture.MakeDraw(fixture.ShowVaryings, isOneDraw == true ? 18 : 6),
                             fixture.MakeDraw(fixture.ShowVaryings, 12)};
    draws[1].FirstVertex = 6;
    for (CpuRasterDraw& draw : draws)
    {
        draw.State.DepthCompare = expected.Compare;
    }
    REQUIRE(fixture.Run({draws, isOneDraw == true ? 1U : 2U}) == CpuGraphStatus::Success);
    const Array<float32> colors = fixture.ReadColors();
    uint32 mismatchCount = 0;
    for (uint32 index = 0; index < 128; ++index)
    {
        const float32 identity = index % 16 < 8 ? expected.Tie : expected.Overlap;
        mismatchCount += colors[usize{index} * 4 + 2] == identity ? 0U : 1U;
    }
    CHECK(mismatchCount == 0);
}

TEST_CASE("Culling follows the clip-space winding", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(8, 8);
    Array<RasterVertex> vertices;
    const RasterVertex a = fixture.MakeVertex(0, 0);
    const RasterVertex b = fixture.MakeVertex(0, 8);
    const RasterVertex c = fixture.MakeVertex(8, 8);
    const bool isCounterClockwise = GENERATE(true, false);
    if (isCounterClockwise == true)
    {
        AddTriangle(vertices, {a, b, c});
    }
    else
    {
        AddTriangle(vertices, {a, c, b});
    }
    fixture.SetVertices(vertices);
    const CpuFrontFace front = GENERATE(CpuFrontFace::CounterClockwise, CpuFrontFace::Clockwise);
    const CpuCullMode cull = GENERATE(CpuCullMode::None, CpuCullMode::Back, CpuCullMode::Front);
    CAPTURE(isCounterClockwise, static_cast<uint32>(front), static_cast<uint32>(cull));
    CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, 3);
    draw.State.Front = front;
    draw.State.Cull = cull;
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    const bool isFront = isCounterClockwise == (front == CpuFrontFace::CounterClockwise);
    const bool isVisible = cull == CpuCullMode::None || isFront == (cull == CpuCullMode::Back);
    CHECK((fixture.Report.FragmentCount != 0) == isVisible);
}

TEST_CASE("The viewport maps clip space and bounds fragments", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(200, 150);
    fixture.Pass.Viewport = { .X = 70, .Y = 33, .Width = 100, .Height = 80 };
    Array<RasterVertex> vertices;
    // Three times the viewport on every side.
    AddRectangle(vertices, fixture, {-230, -207, 470, 353}, 0.5F, 1);
    fixture.SetVertices(vertices);
    CpuRasterDraw draw = fixture.MakeDraw(fixture.CountFragments, 6);
    draw.State = COUNT_STATE;
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    const Array<float32> colors = fixture.ReadColors();
    uint32 mismatchCount = 0;
    for (uint32 y = 0; y < 150; ++y)
    {
        for (uint32 x = 0; x < 200; ++x)
        {
            const bool isInside = x >= 70 && x < 170 && y >= 33 && y < 113;
            mismatchCount += colors[(usize{y} * 200 + x) * 4] == (isInside == true ? 1.0F : 0.0F) ? 0U : 1U;
        }
    }
    CHECK(mismatchCount == 0);
}

TEST_CASE("Discard keeps color and depth, and later passes load them", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(8, 4);
    fixture.Color.ClearColor = {{0.5F, 0.25F, 2, 3}};
    Array<RasterVertex> vertices;
    AddRectangle(vertices, fixture, {0, 0, 4, 4}, 0.25F, DISCARDED_IDENTITY);
    AddRectangle(vertices, fixture, {0, 0, 8, 4}, 0.5F, 9);
    fixture.SetVertices(vertices);
    CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, 6);
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    CHECK(fixture.Report.FragmentCount == 16);
    CHECK(fixture.ReadColors()[0] == 0.5F);
    CHECK(fixture.ReadColors()[3] == 3.0F);
    CHECK(fixture.ReadDepths()[0] == 1.0F);

    // A read-only depth attachment tests without storing, and the color version is loaded.
    fixture.Color.ReadVersion = 1;
    fixture.Color.WriteVersion = 2;
    fixture.Pass.Depth.ReadVersion = 1;
    fixture.Pass.Depth.WriteVersion = CPU_NO_VERSION;
    draw.FirstVertex = 6;
    draw.State.ShouldWriteDepth = false;
    fixture.Pass.Viewport.Width = 4;
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    CHECK(fixture.ReadColors()[2] == 9.0F);
    CHECK(fixture.ReadColors()[usize{7} * 4 + 2] == 2.0F);
    CHECK(fixture.Store.GetLatestVersion(fixture.Pass.Depth.Resource) == 1);
}

TEST_CASE("Colors convert to the attachment format and blend premultiplied", "[render-graph-cpu][raster]")
{
    const CpuTextureFormat format =
        GENERATE(CpuTextureFormat::Rgba8Unorm, CpuTextureFormat::Rgba16Float, CpuTextureFormat::Rgba32Float);
    RasterFixture fixture(4, 4, format);
    fixture.Color.ClearColor = {{0.2F, 0.4F, 0.6F, 1}};
    Array<RasterVertex> vertices;
    // ShowVaryings returns U, V, the identity and 1/W, so W 2 gives alpha one half.
    AddTriangle(vertices,
                {fixture.MakeVertex(0, 0, 0.5F, 2, 0.25F),
                 fixture.MakeVertex(0, 8, 0.5F, 2, 0.25F),
                 fixture.MakeVertex(8, 0, 0.5F, 2, 0.25F)});
    for (RasterVertex& vertex : vertices)
    {
        vertex.Uv[0] = 1.5F;
        vertex.Uv[1] = -0.5F;
    }
    fixture.SetVertices(vertices);
    CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, 3);
    draw.State.Blend = CpuBlendMode::Premultiplied;
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    const CpuResourceVersion color{fixture.Color.Resource, 1};
    if (format == CpuTextureFormat::Rgba8Unorm)
    {
        const Array<uint8> texels = ReadVersion<uint8>(fixture.Store, color, 64);
        CHECK(texels[0] == 255);
        CHECK(texels[1] == 51);
        // 0.25 + 0.6 / 2 = 0.55 lies between two codes.
        CHECK((texels[2] == 140 || texels[2] == 141));
        CHECK(texels[3] == 255);
    }
    else if (format == CpuTextureFormat::Rgba16Float)
    {
        const Array<ludus::foundation::uint16> texels =
            ReadVersion<ludus::foundation::uint16>(fixture.Store, color, 64);
        // 1.6, -0.3 and 1 as binary16.
        CHECK(texels[0] == 0x3E66);
        CHECK((texels[1] == 0xB4CC || texels[1] == 0xB4CD));
        CHECK(texels[3] == 0x3C00);
    }
    else
    {
        const Array<float32> texels = fixture.ReadColors();
        CHECK(math::Abs(texels[0] - 1.6F) < 1.0e-6F);
        CHECK(math::Abs(texels[1] + 0.3F) < 1.0e-6F);
        CHECK(math::Abs(texels[2] - 0.55F) < 1.0e-6F);
        CHECK(texels[3] == 1.0F);
    }
}

TEST_CASE("Indices, base vertices and instances select vertex elements", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(12, 4);
    // A 4 x 4 rectangle in pixel space whose first two vertices are unused.
    Array<RasterVertex> vertices;
    REQUIRE(vertices.TryResize(2) == true);
    constexpr float32 CORNERS[][2] = {{0, 0}, {0, 4}, {4, 4}, {4, 0}};
    for (const float32(&corner)[2] : CORNERS)
    {
        REQUIRE(vertices.TryAdd(fixture.MakeVertex(corner[0], corner[1])) == true);
    }
    fixture.SetVertices(vertices);
    // Instance elements replace the identity and the uv.
    Array<float32> instances;
    for (uint32 index = 0; index < 9; ++index)
    {
        REQUIRE(instances.TryAdd(static_cast<float32>(index)) == true);
    }
    const CpuResourceVersion instanceBuffer = WriteBuffer(fixture.Store, instances);
    const CpuVertexStream streams[] = {fixture.Stream,
                                       {
                                           .Resource = instanceBuffer.Resource,
                                           .ReadVersion = 1,
                                           .Stride = 12,
                                           .IsPerInstance = true,
                                       }};
    fixture.Attributes[1] = { .Location = 1, .Stream = 1, .ByteOffset = 0, .ComponentCount = 2 };
    fixture.Attributes[2] = { .Location = 2, .Stream = 1, .ByteOffset = 8, .ComponentCount = 1 };
    const bool isShort = GENERATE(true, false);
    CAPTURE(isShort);
    // The first three indices are skipped. With base vertex -3 the rest selects elements 2 to 5.
    Array<ludus::foundation::uint16> shortIndices;
    Array<uint32> wideIndices;
    for (const ludus::foundation::uint16 index : {9, 9, 9, 5, 6, 7, 5, 7, 8})
    {
        REQUIRE(shortIndices.TryAdd(index) == true);
        REQUIRE(wideIndices.TryAdd(index) == true);
    }
    REQUIRE(shortIndices.TryAdd(0) == true);
    const CpuResourceVersion indices =
        isShort == true ? WriteBuffer(fixture.Store, shortIndices) : WriteBuffer(fixture.Store, wideIndices);
    CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, 6);
    draw.Streams = streams;
    draw.Indices =
    {
        .Resource = indices.Resource,
        .ReadVersion = 1,
        .Format = isShort == true ? CpuIndexFormat::Uint16 : CpuIndexFormat::Uint32,
    };
    draw.FirstVertex = 3;
    draw.BaseVertex = -3;
    draw.InstanceCount = 2;
    draw.FirstInstance = 1;
    draw.State.DepthCompare = CpuDepthCompare::LessEqual;
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    CHECK(fixture.Report.PrimitiveCount == 4);
    const Array<float32> colors = fixture.ReadColors();
    // Instance 2 overwrites instance 1 with elements 6, 7 and 8.
    CHECK(colors[0] == 6.0F);
    CHECK(colors[1] == 7.0F);
    CHECK(colors[2] == 8.0F);
    CHECK(colors[usize{4} * 4 + 2] == 0.0F);

    SECTION("an index past the vertices fails without publication")
    {
        draw.BaseVertex = 0;
    }
    SECTION("a negative vertex fails")
    {
        draw.BaseVertex = -6;
    }
    SECTION("an instance past its stream fails")
    {
        draw.FirstInstance = 2;
    }
    fixture.Color.WriteVersion = 2;
    fixture.Pass.Depth.WriteVersion = 2;
    CpuRasterDraw empty = draw;
    empty.VertexCount = 0;
    const CpuRasterDraw draws[] = {empty, draw};
    CHECK(fixture.Run(draws) == CpuGraphStatus::AccessViolation);
    CHECK(fixture.Report.FailedPass == 0);
    CHECK(fixture.Report.FailedDraw == 1);
    CHECK(fixture.Report.AccessFailureCount == 1);
    CHECK(fixture.Store.GetLatestVersion(fixture.Color.Resource) == 1);
}

TEST_CASE("Raster output does not depend on the worker count", "[render-graph-cpu][raster][race]")
{
    constexpr uint32 WIDTH = 211;
    constexpr uint32 HEIGHT = 147;
    // More triangles than one batch, so draw order also holds across batches.
    constexpr uint32 TRIANGLE_COUNT = 5000;
    Array<float32> referenceColors;
    Array<float32> referenceDepths;
    for (const uint32 workerCount : {0U, 1U, 3U, 7U})
    {
        CAPTURE(workerCount);
        RasterFixture fixture(WIDTH, HEIGHT);
        JobSystem jobs;
        if (workerCount != 0)
        {
            REQUIRE(jobs.Initialize({ .WorkerCount = workerCount }) == JobStatus::Ok);
            fixture.JobSystemOrNull = &jobs;
        }
        TestRandom random;
        Array<RasterVertex> vertices;
        for (uint32 triangle = 0; triangle < TRIANGLE_COUNT; ++triangle)
        {
            const float32 x = random.GetFloat(-20, WIDTH + 20.0F);
            const float32 y = random.GetFloat(-20, HEIGHT + 20.0F);
            // Coarse depths produce many ties, which the draw order decides.
            const float32 depth = static_cast<float32>(triangle * 7 % 13) / 16.0F;
            RasterVertex corners[3];
            for (RasterVertex& corner : corners)
            {
                corner = fixture.MakeVertex(x + random.GetFloat(-40, 40),
                                            y + random.GetFloat(-40, 40),
                                            depth,
                                            random.GetFloat(0.5F, 3),
                                            static_cast<float32>(triangle % 900));
            }
            AddTriangle(vertices, corners);
        }
        fixture.SetVertices(vertices);
        CpuRasterDraw draws[] = {fixture.MakeDraw(fixture.ShowVaryings, TRIANGLE_COUNT * 3),
                                 fixture.MakeDraw(fixture.ShowVaryings, 300)};
        draws[1].State.DepthCompare = CpuDepthCompare::LessEqual;
        draws[1].State.Blend = CpuBlendMode::Premultiplied;
        REQUIRE(fixture.Run(draws) == CpuGraphStatus::Success);
        CHECK(fixture.Report.MaxJobCount == workerCount + 1);
        if (workerCount == 0)
        {
            referenceColors = fixture.ReadColors();
            referenceDepths = fixture.ReadDepths();
        }
        CHECK(AreEqual(fixture.ReadColors(), referenceColors) == true);
        CHECK(AreEqual(fixture.ReadDepths(), referenceDepths) == true);
    }
}

TEST_CASE("Degenerate and non-finite triangles draw nothing", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(8, 8);
    const float32 infinity = std::numeric_limits<float32>::infinity();
    const float32 notANumber = std::numeric_limits<float32>::quiet_NaN();
    const float32 largest = std::numeric_limits<float32>::max();
    const RasterVertex a = fixture.MakeVertex(0, 0);
    const RasterVertex b = fixture.MakeVertex(0, 8);
    const RasterVertex c = fixture.MakeVertex(8, 8);
    RasterVertex behind = c;
    behind.Position[3] = -1;
    behind.Position[2] = -1;
    Array<RasterVertex> vertices;
    AddTriangle(vertices, {a, a, b});
    AddTriangle(vertices, {a, { .Position = {0, 0, 0, 0} }, { .Position = {0, 0, 0, 0} }});
    AddTriangle(vertices, {{ .Position = {0, 0, 0, 0} }, { .Position = {0, 0, 0, 0} }, { .Position = {0, 0, 0, 0} }});
    AddTriangle(vertices, {behind, behind, behind});
    AddTriangle(vertices, {a, b, { .Position = {notANumber, 0, 0, 1} }});
    AddTriangle(vertices, {a, b, { .Position = {0, 0, 0, infinity} }});
    // Farther than the far plane.
    AddTriangle(vertices,
                {fixture.MakeVertex(0, 0, 1.5F), fixture.MakeVertex(0, 8, 1.5F), fixture.MakeVertex(8, 8, 1.5F)});
    fixture.SetVertices(vertices);
    CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, static_cast<uint32>(vertices.GetSize()));
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    CHECK(fixture.Report.FragmentCount == 0);
    CHECK(fixture.Report.PrimitiveCount == 7);
    CHECK(fixture.Report.NonFinitePrimitiveCount == 2);

    // Extreme finite positions stay inside the fixed-point range.
    Array<RasterVertex> extreme;
    AddTriangle(extreme,
                {{ .Position = {-largest, largest, 0, largest} },
                 { .Position = {-largest, -largest, 0, 1.0e-38F} },
                 { .Position = {largest, -largest, largest, largest} }});
    AddTriangle(extreme, {{ .Position = {largest, largest, 0, -largest} }, b, c});
    fixture.SetVertices(extreme);
    draw.VertexCount = 6;
    fixture.Color.WriteVersion = 2;
    fixture.Pass.Depth.WriteVersion = 2;
    CHECK(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
}

TEST_CASE("A raster pass without draws clears its attachments", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(5, 3, CpuTextureFormat::Rgba8Unorm);
    fixture.Color.ClearColor = {{1, 0.5F, 0, 1}};
    fixture.Pass.Depth.ClearDepth = 0.125F;
    REQUIRE(fixture.Run({}) == CpuGraphStatus::Success);
    const Array<uint8> texels = ReadVersion<uint8>(fixture.Store, {fixture.Color.Resource, 1}, 60);
    CHECK(texels[56] == 255);
    CHECK(texels[57] == 128);
    CHECK(texels[58] == 0);
    CHECK(fixture.ReadDepths()[14] == 0.125F);
}

TEST_CASE("A depth-only pass needs no color output", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(4, 4);
    fixture.Pass.ColorOrNull = nullptr;
    Array<RasterVertex> vertices;
    AddRectangle(vertices, fixture, {0, 0, 4, 4}, 0.25F, 1);
    fixture.SetVertices(vertices);
    const CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, 6);
    REQUIRE(fixture.Run({&draw, 1}) == CpuGraphStatus::Success);
    CHECK(fixture.ReadDepths()[15] == 0.25F);
}

TEST_CASE("Malformed raster passes are rejected before any kernel runs", "[render-graph-cpu][raster][validation]")
{
    RasterFixture fixture(8, 8);
    Array<RasterVertex> vertices;
    AddRectangle(vertices, fixture, {0, 0, 8, 8}, 0.5F, 1);
    fixture.SetVertices(vertices);
    CpuResource smaller;
    CpuResource integers;
    REQUIRE(fixture.Store.CreateTexture({ .Width = 4, .Height = 8 }, smaller) == CpuGraphStatus::Success);
    REQUIRE(fixture.Store.CreateTexture(
                {
                    .Format = CpuTextureFormat::Rgba32Uint,
                    .Width = 8,
                    .Height = 8,
                },
                integers) == CpuGraphStatus::Success);
    CpuRasterDraw draws[] = {fixture.MakeDraw(fixture.ShowVaryings, 6), fixture.MakeDraw(fixture.ShowVaryings, 6)};
    CpuRasterDraw& draw = draws[1];
    CpuKernel unprepared;
    LayoutWriter otherInterpolation = MakeRasterFragmentWriter();
    otherInterpolation.Fields[0].Interpolation = CpuInterpolation::Perspective;
    const CpuKernel unlinked = otherInterpolation.MakeKernel(RunShowVaryings);
    LayoutWriter depthOnlyWriter;
    depthOnlyWriter.SetStage(CpuStage::Fragment)
        .AddBuffer("inputValues", CpuParameterKind::StageInput, CpuResourceAccess::Read, 16)
        .AddBuffer("coverageValues", CpuParameterKind::StageCoverage, CpuResourceAccess::ReadWrite, 4)
        .AddField({ .Interpolation = CpuInterpolation::Position, .ComponentCount = 4 });
    const CpuKernel depthOnly = depthOnlyWriter.MakeKernel(RunShowVaryings);
    CpuGraphStatus expected = CpuGraphStatus::InvalidBinding;
    uint32 expectedDraw = 1;

    SECTION("attachment")
    {
        expectedDraw = CPU_NO_INDEX;
        SECTION("missing depth")
        {
            fixture.Pass.Depth.Resource = {};
            expected = CpuGraphStatus::InvalidResource;
        }
        SECTION("no depth version")
        {
            fixture.Pass.Depth.WriteVersion = CPU_NO_VERSION;
            fixture.Pass.ColorOrNull = nullptr;
        }
        SECTION("clear depth")
        {
            fixture.Pass.Depth.ClearDepth = GENERATE(-0.5F, 1.5F, std::numeric_limits<float32>::quiet_NaN());
        }
        SECTION("clear color")
        {
            fixture.Color.ClearColor[2] = std::numeric_limits<float32>::infinity();
        }
        SECTION("extent")
        {
            fixture.Color.Resource = smaller;
        }
        SECTION("integer color")
        {
            fixture.Color.Resource = integers;
        }
        SECTION("depth as color")
        {
            fixture.Color.Resource = fixture.Pass.Depth.Resource;
        }
        SECTION("buffer as color")
        {
            fixture.Color.Resource = fixture.Stream.Resource;
        }
        SECTION("viewport")
        {
            fixture.Pass.Viewport = GENERATE(CpuRectangle{ .Width = 0, .Height = 8 },
                                             CpuRectangle{ .X = 1, .Width = 8, .Height = 8 },
                                             CpuRectangle{ .Y = 0xFFFFFFFF, .Width = 8, .Height = 8 });
            expected = CpuGraphStatus::InvalidDispatch;
        }
        SECTION("skipped version")
        {
            fixture.Color.WriteVersion = 3;
            expected = CpuGraphStatus::InvalidVersion;
        }
    }
    SECTION("missing kernel")
    {
        draw.FragmentOrNull = nullptr;
        expected = CpuGraphStatus::InvalidArgument;
    }
    SECTION("unprepared kernel")
    {
        draw.VertexOrNull = &unprepared;
        expected = CpuGraphStatus::NotInitialized;
    }
    SECTION("swapped stages")
    {
        draw.VertexOrNull = &fixture.ShowVaryings;
        expected = CpuGraphStatus::IncompatibleKernel;
    }
    SECTION("unlinked varying")
    {
        draw.FragmentOrNull = &unlinked;
        expected = CpuGraphStatus::IncompatibleKernel;
    }
    SECTION("fragment without color")
    {
        draw.FragmentOrNull = &depthOnly;
        expected = CpuGraphStatus::IncompatibleKernel;
    }
    SECTION("state")
    {
        draw.State.DepthCompare = static_cast<CpuDepthCompare>(7);
        expected = CpuGraphStatus::InvalidArgument;
    }
    SECTION("partial triangle")
    {
        draw.VertexCount = 5;
        expected = CpuGraphStatus::InvalidDispatch;
    }
    SECTION("base vertex without indices")
    {
        draw.BaseVertex = 1;
        expected = CpuGraphStatus::InvalidDispatch;
    }
    SECTION("vertex range overflow")
    {
        draw.FirstVertex = 0xFFFFFFFF;
        expected = CpuGraphStatus::InvalidDispatch;
    }
    SECTION("index range")
    {
        draw.Indices = { .Resource = fixture.Stream.Resource, .ReadVersion = 1 };
        draw.FirstVertex = 6 * 7 - 5;
    }
    SECTION("index alignment")
    {
        draw.Indices = { .Resource = fixture.Stream.Resource, .ReadVersion = 1, .ByteOffset = 2 };
    }
    SECTION("stream stride")
    {
        fixture.Stream.Stride = 0;
        expectedDraw = 0;
    }
    SECTION("stream version")
    {
        fixture.Stream.ReadVersion = 2;
        expectedDraw = 0;
        expected = CpuGraphStatus::InvalidVersion;
    }
    SECTION("missing attribute")
    {
        draw.Attributes = {fixture.Attributes, 2};
    }
    SECTION("attribute components")
    {
        fixture.Attributes[1].ComponentCount = 1;
        expectedDraw = 0;
    }
    SECTION("attribute outside its element")
    {
        fixture.Attributes[2].ByteOffset = 28;
        expectedDraw = 0;
    }
    SECTION("attribute stream")
    {
        fixture.Attributes[2].Stream = 1;
        expectedDraw = 0;
    }
    SECTION("unknown attribute")
    {
        fixture.Attributes[2].Location = 5;
        expectedDraw = 0;
    }
    SECTION("unexpected binding")
    {
        static constexpr CpuPassBinding EXTRA[] = {{}};
        draw.VertexBindings = EXTRA;
    }
    SECTION("depth write without a version")
    {
        fixture.Pass.Depth.ReadVersion = 1;
        fixture.Pass.Depth.WriteVersion = CPU_NO_VERSION;
        expectedDraw = 0;
    }
    SECTION("primitive budget")
    {
        draw.InstanceCount = 0x7FFFFFFF;
        expected = CpuGraphStatus::BudgetExceeded;
    }
    CHECK(fixture.Run(draws) == expected);
    CHECK(fixture.Report.FailedPass == 0);
    CHECK(fixture.Report.FailedDraw == expectedDraw);
    CHECK(fixture.Report.PrimitiveCount == 0);
    CHECK(fixture.Store.GetLatestVersion(fixture.Color.Resource) ==
          (fixture.Color.Resource == fixture.Stream.Resource ? 1U : 0U));
    CHECK(fixture.Store.GetSnapshot().LiveVersionCount == 1);
}

TEST_CASE("A raster pass excludes a dispatch", "[render-graph-cpu][raster][validation]")
{
    RasterFixture fixture(4, 4);
    CpuPass pass;
    pass.RasterOrNull = &fixture.Pass;
    pass.KernelOrNull = &fixture.Vertex;
    CHECK(fixture.Executor.Execute(fixture.Store, { .Passes = {&pass, 1} }, fixture.Report) ==
          CpuGraphStatus::InvalidArgument);
    // A raster kernel cannot run as a dispatch.
    pass = MakePass(fixture.Vertex, {}, {});
    CHECK(fixture.Executor.Execute(fixture.Store, { .Passes = {&pass, 1} }, fixture.Report) ==
          CpuGraphStatus::IncompatibleKernel);
}

TEST_CASE("Failing, cancelled and oversized raster passes publish nothing", "[render-graph-cpu][raster]")
{
    RasterFixture fixture(130, 70);
    Array<RasterVertex> vertices;
    AddRectangle(vertices, fixture, {0, 0, 130, 70}, 0.5F, 1);
    AddRectangle(vertices, fixture, {100, 0, 130, 70}, 0.25F, FAILING_IDENTITY);
    fixture.SetVertices(vertices);
    const CpuResourceStoreSnapshot before = fixture.Store.GetSnapshot();
    CpuRasterDraw draw = fixture.MakeDraw(fixture.ShowVaryings, 12);
    CpuPass pass;
    pass.RasterOrNull = &fixture.Pass;
    fixture.Pass.Draws = {&draw, 1};

    SECTION("fragment access failure")
    {
        CHECK(fixture.Run({&draw, 1}) == CpuGraphStatus::AccessViolation);
        CHECK(fixture.Report.FailedDraw == 0);
        CHECK(fixture.Report.AccessFailureCount != 0);
    }
    SECTION("cancellation")
    {
        draw.VertexCount = 6;
        const uint32 allowedPolls = GENERATE(0U, 1U, 2U, 3U);
        std::atomic<uint32> pollCount{0};
        struct Request final
        {
            std::atomic<uint32>& PollCount;
            uint32 AllowedPolls;
        } request{pollCount, allowedPolls};
        const CpuCancellation cancellation
        {
            .IsRequestedOrNull =
                [](void* contextOrNull) noexcept {
                    Request& state = *static_cast<Request*>(contextOrNull);
                    return state.PollCount.fetch_add(1) >= state.AllowedPolls;
                },
            .ContextOrNull = &request,
        };
        CHECK(fixture.Executor.Execute(fixture.Store,
                                       { .Passes = {&pass, 1}, .Cancellation = cancellation },
                                       fixture.Report) == CpuGraphStatus::Cancelled);
    }
    SECTION("primitive limit")
    {
        CpuGraphExecutor limited;
        REQUIRE(limited.Initialize({ .MaxPrimitivesPerPass = 3 }) == CpuGraphStatus::Success);
        CHECK(limited.Execute(fixture.Store,
                              {
                                  .Passes = {&pass, 1},
                              },
                              fixture.Report) == CpuGraphStatus::BudgetExceeded);
    }
    CHECK(fixture.Store.GetLatestVersion(fixture.Color.Resource) == 0);
    CHECK(fixture.Store.GetLatestVersion(fixture.Pass.Depth.Resource) == 0);
    CHECK(fixture.Store.GetSnapshot().LiveVersionCount == before.LiveVersionCount);
    CHECK(fixture.Store.GetSnapshot().LiveBytes == before.LiveBytes);
}
