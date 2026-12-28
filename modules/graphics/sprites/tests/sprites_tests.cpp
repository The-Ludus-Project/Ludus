#include <ludus/graphics/sprites/sprites.hpp>

#include <ludus/content/sprite_atlas/sprite_atlas_writer.h>
#include <ludus/foundation/containers/array.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::graphics;
using namespace ludus::graphics::sprites;
using namespace ludus::content::sprite_atlas;
using ludus::foundation::Array;
using ludus::foundation::float32;
namespace math = ludus::foundation::math;

constexpr uint32 COLUMNS = 3;
constexpr uint32 ROWS = 2;
constexpr uint32 CELL_EXTENT = 8;
constexpr SpriteTarget TARGET{ .Width = 64, .Height = 48 };

/// Six cells whose visible texels are the block [1, 4) x [2, 7), so every trimmed frame is off centre.
Array<uint8> CookBlocks(bool shouldTrim, uint32 maxPageExtent = ludus::content::sprite_format::MAX_PAGE_EXTENT)
{
    Array<uint8> texels;
    REQUIRE(texels.TryResize(usize{COLUMNS} * ROWS * CELL_EXTENT * CELL_EXTENT * 4, uint8{0}));
    for (uint32 y = 0; y < ROWS * CELL_EXTENT; ++y)
    {
        for (uint32 x = 0; x < COLUMNS * CELL_EXTENT; ++x)
        {
            const uint32 cellX = x % CELL_EXTENT;
            const uint32 cellY = y % CELL_EXTENT;
            texels[(usize{y} * COLUMNS * CELL_EXTENT + x) * 4 + 3] =
                cellX >= 1 && cellX < 4 && cellY >= 2 && cellY < 7 ? 255 : 0;
        }
    }
    Array<uint8> bytes;
    SpriteCookReport report;
    SpriteAtlasDiagnostic diagnostic;
    REQUIRE(CookSpriteAtlas(
                {
                    .Width = COLUMNS * CELL_EXTENT,
                    .Height = ROWS * CELL_EXTENT,
                    .Texels = texels,
                    .Columns = COLUMNS,
                    .Rows = ROWS,
                    .FrameCount = COLUMNS * ROWS,
                },
                { .PivotX = 4, .PivotY = 8, .MaxPageExtent = maxPageExtent, .ShouldTrim = shouldTrim },
                bytes,
                report,
                diagnostic) == SpriteAtlasStatus::Ok);
    return bytes;
}

SpriteAtlasView Read(const Array<uint8>& bytes)
{
    SpriteAtlasView view;
    SpriteAtlasDiagnostic diagnostic;
    REQUIRE(ReadSpriteAtlas(bytes, view, diagnostic) == SpriteAtlasStatus::Ok);
    return view;
}

float32 GetPixelX(const renderer::OverlayVertex& vertex)
{
    return (vertex.Clip.X + 1) * 0.5F * static_cast<float32>(TARGET.Width);
}

float32 GetPixelY(const renderer::OverlayVertex& vertex)
{
    return (1 - vertex.Clip.Y) * 0.5F * static_cast<float32>(TARGET.Height);
}

rhi::RasterStatus Append(renderer::OverlayList& inoutList,
                         const SpriteAtlasView& atlas,
                         ludus::foundation::BorrowedView<const SpriteInstance> sprites)
{
    SpriteReport report;
    SpriteAtlasDiagnostic diagnostic;
    return AppendSprites(inoutList, atlas, sprites, TARGET, report, diagnostic);
}
} // namespace

TEST_CASE("A trimmed sprite lands on its source cell's pixels at whole scales and mirrored", "[renderer][sprites]")
{
    const Array<uint8> bytes = CookBlocks(true);
    const SpriteAtlasView atlas = Read(bytes);
    for (const uint32 scale : {uint32{1}, uint32{3}})
    {
        INFO("scale " << scale);
        renderer::OverlayList list;
        REQUIRE(list.Initialize() == rhi::RasterStatus::Ready);
        const SpriteInstance sprites[]{
            { .Anchor = {30, 40}, .Scale = scale },
            { .Anchor = {30, 40}, .Scale = scale, .IsMirrored = true, .Order = 1 },
        };
        REQUIRE(Append(list, atlas, sprites) == rhi::RasterStatus::Ready);
        REQUIRE(list.VertexCount() == 2 * SPRITE_VERTEX_COUNT);
        const renderer::OverlayVertex* plain = list.Vertices();
        const renderer::OverlayVertex* mirrored = plain + SPRITE_VERTEX_COUNT;
        const float32 size = static_cast<float32>(scale);
        // The visible block is columns 1..3 and rows 2..6 of a cell whose pivot is column 4, row 8.
        CHECK(GetPixelX(plain[0]) == 30 - 3 * size);
        CHECK(GetPixelX(plain[2]) == 30);
        CHECK(GetPixelY(plain[0]) == 40 - 6 * size);
        CHECK(GetPixelY(plain[2]) == 40 - 1 * size);
        CHECK(GetPixelX(mirrored[0]) == 30);
        CHECK(GetPixelX(mirrored[2]) == 30 + 3 * size);
        CHECK(GetPixelY(mirrored[0]) == GetPixelY(plain[0]));
        // Mirroring swaps the columns of one slot and keeps its rows.
        CHECK(mirrored[0].Coverage.X == plain[2].Coverage.X);
        CHECK(mirrored[2].Coverage.X == plain[0].Coverage.X);
        CHECK(mirrored[0].Coverage.Y == plain[0].Coverage.Y);
        CHECK(mirrored[2].Coverage.Y == plain[2].Coverage.Y);
    }
}

TEST_CASE("Sprites draw by layer, then order, then input order", "[renderer][sprites]")
{
    const Array<uint8> bytes = CookBlocks(true);
    const SpriteAtlasView atlas = Read(bytes);
    renderer::OverlayList list;
    REQUIRE(list.Initialize() == rhi::RasterStatus::Ready);
    const SpriteInstance sprites[]{
        { .Anchor = {10, 20}, .Tint = {0.1F, 0, 0, 1}, .Layer = 1 },
        { .Anchor = {10, 20}, .Tint = {0.2F, 0, 0, 1}, .Order = 5 },
        { .Anchor = {10, 20}, .Tint = {0.3F, 0, 0, 1}, .Order = -5 },
        { .Anchor = {10, 20}, .Tint = {0.4F, 0, 0, 1}, .Layer = -1, .Order = 9 },
        { .Anchor = {10, 20}, .Tint = {0.5F, 0, 0, 1}, .Order = 5 },
    };
    SpriteReport report;
    SpriteAtlasDiagnostic diagnostic;
    REQUIRE(AppendSprites(list, atlas, sprites, TARGET, report, diagnostic) == rhi::RasterStatus::Ready);
    const float32 expected[]{0.4F, 0.3F, 0.2F, 0.5F, 0.1F};
    for (usize i = 0; i < 5; ++i)
    {
        CHECK(list.Vertices()[i * SPRITE_VERTEX_COUNT].Color.X == expected[i]);
    }
    CHECK(report.Runs == 3);
    CHECK(report.BatchBreaks == 2);
    CHECK(list.CommandCount() == 3);
    CHECK(list.Commands()[1].Count == 3 * SPRITE_VERTEX_COUNT);
}

TEST_CASE("A sprite run never crosses a scissor, blend mode, atlas page or layer change", "[renderer][sprites]")
{
    // Two cells per page.
    const Array<uint8> bytes = CookBlocks(false, 20);
    const SpriteAtlasView atlas = Read(bytes);
    REQUIRE(atlas.GetInfo().PageCount == 2);
    renderer::OverlayList list;
    REQUIRE(list.Initialize() == rhi::RasterStatus::Ready);
    const SpriteInstance sprites[]{
        { .Frame = 0, .Anchor = {10, 20} },
        { .Frame = 1, .Anchor = {20, 20} },
        { .Frame = 5, .Anchor = {30, 20} },
        { .Frame = 5, .Anchor = {40, 20}, .Blend = renderer::OverlayBlend::Additive },
        { .Frame = 5, .Anchor = {40, 20}, .Blend = renderer::OverlayBlend::Additive, .Layer = 2 },
    };
    SpriteReport report;
    SpriteAtlasDiagnostic diagnostic;
    REQUIRE(AppendSprites(list, atlas, sprites, TARGET, report, diagnostic) == rhi::RasterStatus::Ready);
    CHECK(report.Runs == 4);
    CHECK(list.CommandCount() == 4);
    CHECK(list.Commands()[0].Count == 2 * SPRITE_VERTEX_COUNT);
    CHECK(list.Commands()[1].Style.Page == 1);
    CHECK(list.Commands()[2].Style.Blend == renderer::OverlayBlend::Additive);
    CHECK(list.Commands()[3].Style.Layer == 2);

    SpriteTarget scissored = TARGET;
    scissored.HasScissor = true;
    scissored.Scissor = {32, 0, 16, 48};
    REQUIRE(AppendSprites(list, atlas, {sprites + 4, 1}, scissored, report, diagnostic) == rhi::RasterStatus::Ready);
    CHECK(report.Runs == 1);
    CHECK(list.CommandCount() == 5);
    // The cell covers columns 36..43 and rows 12..19, all inside the scissor.
    CHECK(report.Fragments == uint64{CELL_EXTENT} * CELL_EXTENT);
    // Matching state continues the last run.
    REQUIRE(AppendSprites(list, atlas, {sprites + 4, 1}, scissored, report, diagnostic) == rhi::RasterStatus::Ready);
    CHECK(report.Runs == 0);
    CHECK(list.CommandCount() == 5);
}

TEST_CASE("A rejected sprite leaves the overlay list unchanged", "[renderer][sprites]")
{
    const Array<uint8> bytes = CookBlocks(true);
    const SpriteAtlasView atlas = Read(bytes);
    renderer::OverlayList list;
    SpriteInstance sprites[2]{{ .Anchor = {10, 20} }, { .Frame = COLUMNS * ROWS, .Anchor = {10, 20} }};
    CHECK(Append(list, atlas, sprites) == rhi::RasterStatus::NotReady);
    REQUIRE(list.Initialize() == rhi::RasterStatus::Ready);
    SpriteReport report{ .Quads = 7 };
    SpriteAtlasDiagnostic diagnostic;
    CHECK(AppendSprites(list, atlas, sprites, TARGET, report, diagnostic) == rhi::RasterStatus::InvalidDescription);
    CHECK(diagnostic.Status == SpriteAtlasStatus::FrameUnavailable);
    CHECK(diagnostic.Value == COLUMNS * ROWS);
    CHECK(report.Quads == 7);
    sprites[1] = { .Scale = 0 };
    CHECK(Append(list, atlas, sprites) == rhi::RasterStatus::InvalidDescription);
    sprites[1] = { .Tint = {2, 0, 0, 1} };
    CHECK(Append(list, atlas, sprites) == rhi::RasterStatus::InvalidDescription);
    CHECK(Append(list, SpriteAtlasView{}, sprites) == rhi::RasterStatus::InvalidDescription);
    CHECK(list.VertexCount() == 0);
    CHECK(list.CommandCount() == 0);

    // Sprites outside the target cost nothing.
    const SpriteInstance outside[]{{ .Anchor = {-100, 20} }, { .Anchor = {2147483647, -2147483647} }};
    REQUIRE(AppendSprites(list, atlas, outside, TARGET, report, diagnostic) == rhi::RasterStatus::Ready);
    CHECK(report.Culled == 2);
    CHECK(list.VertexCount() == 0);
}

TEST_CASE("World positions snap to pixel corners and scales stay whole", "[renderer][sprites]")
{
    const math::Matrix4 identity = math::Matrix4::Identity();
    PixelPoint pixel;
    REQUIRE(TrySnapToPixel(identity, {0, 0, 0}, 64, 48, pixel));
    CHECK(pixel.X == 32);
    CHECK(pixel.Y == 24);
    // A quarter pixel rounds down and three quarters round up; +Y is up in the World and down in pixels.
    REQUIRE(TrySnapToPixel(identity, {2.0F / 64 * 0.25F, 2.0F / 48 * 0.75F, 0}, 64, 48, pixel));
    CHECK(pixel.X == 32);
    CHECK(pixel.Y == 23);
    CHECK(TrySnapToPixel(identity, {0, 0, 0}, 0, 48, pixel) == false);
    CHECK(ComputeIntegerScale(47.9F, 16) == 2);
    CHECK(ComputeIntegerScale(48.0F, 16) == 3);
    CHECK(ComputeIntegerScale(47.99999F, 16) == 3);
    CHECK(ComputeIntegerScale(3, 16) == 1);
    CHECK(ComputeIntegerScale(1.0e9F, 1) == MAX_SPRITE_SCALE);
}

TEST_CASE("A World sprite takes its whole scale from the projected cell height", "[sprites]")
{
    // An identity view maps [-1, 1] onto the target, so one world unit is half its height.
    constexpr uint32 EXTENT = 256;
    constexpr uint32 CELL = 32;
    SpriteInstance placed;
    WorldSprite sprite{ .PositionWorld = {0.001F, 0, 0}, .HeightWorld = 0.6F, .Frame = 3, .IsMirrored = true };
    REQUIRE(TryPlaceSprite(math::Matrix4::Identity(), sprite, CELL, EXTENT, EXTENT, placed) == true);
    // 76.8 pixels hold a 32-texel cell twice.
    CHECK(placed.Scale == 2);
    CHECK(placed.Anchor.X == EXTENT / 2);
    CHECK(placed.Anchor.Y == EXTENT / 2);
    CHECK(placed.Frame == 3);
    CHECK(placed.IsMirrored == true);
    REQUIRE(TryPlaceSprite(math::Matrix4::Identity(), sprite, CELL, EXTENT * 2, EXTENT * 2, placed) == true);
    CHECK(placed.Scale == 4);
    sprite.HeightWorld = 0;
    CHECK(TryPlaceSprite(math::Matrix4::Identity(), sprite, CELL, EXTENT, EXTENT, placed) == false);
    CHECK(placed.Scale == 4);
}
