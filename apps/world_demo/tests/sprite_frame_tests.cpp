#include "internal/actor_sprites.h"
#include "internal/frame_renderer.h"
#include "tests/frame_gpu.h"
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ludus/content/sprite_atlas/sprite_atlas_writer.h>
#include <ludus/foundation/containers/array.hpp>
#include <string>
using namespace ludus::world_demo;
namespace sprite_atlas = ludus::content::sprite_atlas;
namespace sprites = ludus::graphics::sprites;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
namespace
{
constexpr uint32 SMALL_WIDTH = 192;
constexpr uint32 SMALL_HEIGHT = 128;
// Three metres over 128 pixels leave 34 for a 0.8 m actor: one 32-texel cell, and two at twice the height.
constexpr float32 VERTICAL_SPAN = 3;
constexpr float32 ACTOR_HEIGHT = 0.8F;
// Rounding of the 8-bit linear scene target and the 8-bit display image.
constexpr int32 CHANNEL_TOLERANCE = 2;
// Precision of a hardware sRGB decode and tint, a tenth of one step of the linear target. It only decides which way a
// value halfway between two steps rounds.
constexpr float32 SAMPLE_TOLERANCE = 0.1F / 255.0F;
constexpr uint32 CELL = 32;
constexpr uint32 SHEET_COLUMNS = 3;
constexpr uint32 SHEET_ROWS = 2;
constexpr uint32 SHEET_FRAMES = SHEET_COLUMNS * SHEET_ROWS;

struct Image final
{
    uint32 Width = 0;
    uint32 Height = 0;
    // An image without pixels yet names only its size; without this initializer that is a warning.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    Array<uint8> Pixels{};
};

/// A room of one floor seen by a fixed camera, at a fractional position so that snapping matters.
RenderFrame MakeFloorFrame()
{
    RenderFrame frame;
    frame.Draws[0] = { .HalfExtent = {8, 8}, .Color = {0.1F, 0.2F, 0.05F, 1} };
    frame.Count = 1;
    frame.Camera.Pose.Position = {0.137, -0.071, 1};
    frame.Camera.Lens.Projection = ludus::gameplay::camera::CameraProjection::OrthographicFinite;
    frame.Camera.Lens.VerticalSpan = VERTICAL_SPAN;
    frame.Camera.Lens.NearPlane = 0.1F;
    frame.Camera.Lens.FarPlane = 2;
    return frame;
}

/// Present one accepted frame and read the display image back.
Image Capture(const Gpu& gpu,
              FrameRenderer& inoutRenderer,
              const RenderFrame& frame,
              BorrowedView<const sprites::WorldSprite> drawn,
              uint32 width,
              uint32 height)
{
    REQUIRE(rhi::SetFrameTarget(gpu.Device, gpu.Surface, { .Width = width, .Height = height }) ==
            rhi::DeviceStatus::Ready);
    // Every retry is one frame of a player: earlier views keep presenting until this one is accepted and drawable.
    REQUIRE(WaitFor(gpu, [&] {
                const rhi::RasterStatus status = inoutRenderer.Update(frame, width, height, nullptr, {}, drawn);
                rhi::SubmissionToken unused;
                (void)inoutRenderer.Present(gpu.Surface, unused);
                return status;
            }) == rhi::RasterStatus::Ready);
    Image image{ .Width = width, .Height = height };
    REQUIRE(image.Pixels.TryResize(static_cast<usize>(width) * height * BYTES_PER_PIXEL) == true);
    // Two presentations: the first may still be the previous view, which promotes this one afterwards.
    for (int32 pass = 0; pass < 2; ++pass)
    {
        rhi::SubmissionToken completion;
        REQUIRE(WaitFor(gpu, [&] { return inoutRenderer.Present(gpu.Surface, completion); }) ==
                rhi::RasterStatus::Ready);
        REQUIRE(WaitFor(gpu, [&] { return rhi::GetStatus(gpu.Device, completion); }) == rhi::RasterStatus::Ready);
    }
    ludus::graphics::renderer::ViewportFrame lease;
    ludus::graphics::renderer::ViewportImage texture;
    REQUIRE(WaitFor(gpu, [&] { return inoutRenderer.Acquire(lease, texture); }) == rhi::RasterStatus::Ready);
    REQUIRE(texture.Width == width);
    REQUIRE(texture.Height == height);
    ReadTexture(gpu, texture.Texture, width, height, image.Pixels.GetData());
    REQUIRE(inoutRenderer.Release(lease) == rhi::RasterStatus::Ready);
    return image;
}

usize CountDifferences(const Image& first, const Image& second)
{
    REQUIRE(first.Pixels.GetSize() == second.Pixels.GetSize());
    usize count = 0;
    for (usize i = 0; i < first.Pixels.GetSize(); ++i)
    {
        count += first.Pixels[i] == second.Pixels[i] ? 0 : 1;
    }
    return count;
}

float32 DecodeSrgb(uint8 code)
{
    const float32 value = static_cast<float32>(code) / 255.0F;
    return value <= 0.04045F ? value / 12.92F : std::pow((value + 0.055F) / 1.055F, 2.4F);
}

/// The display code of an opaque linear colour, restated from renderer_output.lusl as frame_renderer_tests does.
int32 GetDisplayCode(float32 linear)
{
    const float32 stored = std::round(linear * 255.0F) / 255.0F;
    const float32 mapped = stored / (1 + stored);
    const float32 encoded = mapped <= 0.0031308F ? 12.92F * mapped : 1.055F * std::pow(mapped, 1 / 2.4F) - 0.055F;
    return static_cast<int32>(std::lround(encoded * 255.0F));
}

/// Source texel of a cell, read through the frame's trimmed offset; false where the cell is transparent.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a cell's slot, then a texel's column and row in it.
bool TryReadTexel(const sprite_atlas::SpriteAtlasView& atlas, uint32 slot, uint32 column, uint32 row, uint8* outTexel)
{
    sprite_atlas::SpriteFrame frame;
    sprite_atlas::SpriteAtlasDiagnostic diagnostic;
    REQUIRE(atlas.TryGetFrame(slot, frame, diagnostic) == sprite_atlas::SpriteAtlasStatus::Ok);
    if (column < frame.OffsetX || row < frame.OffsetY || column >= frame.OffsetX + frame.Width ||
        row >= frame.OffsetY + frame.Height)
    {
        return false;
    }
    const sprite_atlas::SpritePage page = atlas.GetPage(frame.Page);
    const usize offset =
        ((frame.Y + row - frame.OffsetY) * static_cast<usize>(page.Width) + frame.X + column - frame.OffsetX) *
        BYTES_PER_PIXEL;
    if (page.Texels[offset + 3] == 0)
    {
        return false;
    }
    for (usize channel = 0; channel < BYTES_PER_PIXEL; ++channel)
    {
        outTexel[channel] = page.Texels[offset + channel];
    }
    return true;
}

/// Compare a capture with a per-pixel reference: the topmost opaque texel, or exactly the background.
void CheckAgainstReference(const Image& actual,
                           const Image& background,
                           const sprite_atlas::SpriteAtlasView& atlas,
                           BorrowedView<const sprites::WorldSprite> painterOrder,
                           uint32 expectedScale)
{
    const sprite_atlas::SpriteAtlasInfo& info = atlas.GetInfo();
    const float64 pixelsPerMetre = actual.Height / static_cast<float64>(VERTICAL_SPAN);
    usize covered = 0;
    usize mismatches = 0;
    for (uint32 y = 0; y < actual.Height; ++y)
    {
        for (uint32 x = 0; x < actual.Width; ++x)
        {
            const uint8* pixel = actual.Pixels.GetData() + (static_cast<usize>(y) * actual.Width + x) * BYTES_PER_PIXEL;
            const uint8* expected =
                background.Pixels.GetData() + (static_cast<usize>(y) * actual.Width + x) * BYTES_PER_PIXEL;
            const sprites::WorldSprite* topOrNull = nullptr;
            uint8 texel[BYTES_PER_PIXEL]{};
            for (const sprites::WorldSprite& sprite : painterOrder)
            {
                // The pivot's projected position, rounded to a pixel corner: +Y is up in metres and down in pixels.
                const float64 anchorX = std::floor(
                    actual.Width * 0.5 + (static_cast<float64>(sprite.PositionWorld.X) - 0.137) * pixelsPerMetre + 0.5);
                const float64 anchorY =
                    std::floor(actual.Height * 0.5 -
                               (static_cast<float64>(sprite.PositionWorld.Y) + 0.071) * pixelsPerMetre + 0.5);
                const int32 scale = static_cast<int32>(expectedScale);
                const int32 deltaX = static_cast<int32>(x) - static_cast<int32>(anchorX);
                const int32 deltaY = static_cast<int32>(y) - static_cast<int32>(anchorY);
                const int32 columnFromPivot = static_cast<int32>(std::floor(static_cast<float64>(deltaX) / scale));
                const int32 rowFromPivot = static_cast<int32>(std::floor(static_cast<float64>(deltaY) / scale));
                const int32 column = sprite.IsMirrored == true ? static_cast<int32>(info.PivotX) - 1 - columnFromPivot
                                                               : static_cast<int32>(info.PivotX) + columnFromPivot;
                const int32 row = static_cast<int32>(info.PivotY) + rowFromPivot;
                if (column >= 0 && row >= 0 && column < static_cast<int32>(info.CellWidth) &&
                    row < static_cast<int32>(info.CellHeight) &&
                    TryReadTexel(atlas, sprite.Frame, static_cast<uint32>(column), static_cast<uint32>(row), texel))
                {
                    topOrNull = &sprite;
                }
            }
            bool isMatch = true;
            if (topOrNull == nullptr)
            {
                for (usize channel = 0; channel < BYTES_PER_PIXEL; ++channel)
                {
                    isMatch = isMatch && pixel[channel] == expected[channel];
                }
            }
            else
            {
                ++covered;
                const float32 tint[]{topOrNull->Tint.X, topOrNull->Tint.Y, topOrNull->Tint.Z};
                for (usize channel = 0; channel < 3; ++channel)
                {
                    const float32 linear = DecodeSrgb(texel[channel]) * tint[channel];
                    const int32 code = pixel[channel];
                    isMatch = isMatch && code >= GetDisplayCode(linear - SAMPLE_TOLERANCE) - CHANNEL_TOLERANCE &&
                              code <= GetDisplayCode(linear + SAMPLE_TOLERANCE) + CHANNEL_TOLERANCE;
                }
            }
            mismatches += isMatch == true ? 0 : 1;
        }
    }
    CHECK(mismatches == 0);
    CHECK(covered > static_cast<usize>(100) * expectedScale * expectedScale);
}

Array<uint8> ReadFixture(const char* name)
{
    const std::string path = std::string(LUDUS_WORLD_SPRITE_FIXTURES) + "/" + name;
    std::FILE* fileOrNull = std::fopen(path.c_str(), "rb");
    REQUIRE(fileOrNull != nullptr);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(ludus::content::sprite_format::MAX_PAGE_EXTENT * BYTES_PER_PIXEL * 4) == true);
    const usize size = std::fread(bytes.GetData(), 1, bytes.GetSize(), fileOrNull);
    REQUIRE(std::fclose(fileOrNull) == 0);
    REQUIRE(bytes.TryResize(size) == true);
    return bytes;
}

sprite_atlas::SpriteAtlasView ReadAtlas(BorrowedView<const uint8> bytes)
{
    sprite_atlas::SpriteAtlasView atlas;
    sprite_atlas::SpriteAtlasDiagnostic diagnostic;
    REQUIRE(sprite_atlas::ReadSpriteAtlas(bytes, atlas, diagnostic) == sprite_atlas::SpriteAtlasStatus::Ok);
    return atlas;
}

void PrepareRenderer(const Gpu& gpu, const sprite_atlas::SpriteAtlasView& atlas, FrameRenderer& inoutRenderer)
{
    REQUIRE(inoutRenderer.SetSpriteAtlas(atlas) == true);
    REQUIRE(WaitFor(gpu, [&] { return inoutRenderer.Prepare(gpu.Device); }) == rhi::RasterStatus::Ready);
    CHECK(inoutRenderer.SetSpriteAtlas(atlas) == false);
}

sprites::WorldSprite MakeSprite(float32 x, float32 y, uint32 frame, bool isMirrored, int32 layer)
{
    return
    {
        .PositionWorld = {x, y, 0},
        .HeightWorld = ACTOR_HEIGHT,
        .Frame = frame,
        .IsMirrored = isMirrored,
        .Tint = layer == PLAYER_SPRITE_LAYER ? ludus::foundation::math::Vector4{1, 0.65F, 0.15F, 1}
                                             : ludus::foundation::math::Vector4{0.9F, 0.15F, 0.2F, 1},
        .Layer = layer,
    };
}
} // namespace

TEST_CASE("Actor sprites match their source texels at two whole scales, mirrored and across a resize",
          "[world-demo][renderer][gpu][sprites]")
{
    Gpu gpu;
    CreateHeadlessGpu(gpu, SMALL_WIDTH, SMALL_HEIGHT);
    Array<uint8> marker;
    sprite_atlas::SpriteAtlasView atlas;
    uint32 baseScale = 1;
    SECTION("Actor sheet")
    {
        atlas = ReadAtlas(GetBuiltinSpriteAtlas());
    }
    SECTION("Marker sheet, opaque to every cell edge")
    {
        marker = ReadFixture("marker.luspr");
        atlas = ReadAtlas({marker.GetData(), marker.GetSize()});
        baseScale = 2;
    }
    FrameRenderer renderer;
    PrepareRenderer(gpu, atlas, renderer);
    const RenderFrame frame = MakeFloorFrame();
    // Slots 2 and 3 are the end of the first row and the start of the second. The player overlaps two guards.
    const sprites::WorldSprite painterOrder[]{
        MakeSprite(-1.3F, 0.52F, 2, false, GUARD_SPRITE_LAYER),
        MakeSprite(-0.31F, 0.43F, 3, false, GUARD_SPRITE_LAYER),
        MakeSprite(0.77F, -0.2F, 3, true, GUARD_SPRITE_LAYER),
        MakeSprite(1.61F, 0.9F, 5, true, GUARD_SPRITE_LAYER),
        MakeSprite(0.42F, 0.05F, 0, false, PLAYER_SPRITE_LAYER),
    };
    // The player is submitted first, so only its layer can put it on top.
    const sprites::WorldSprite submitted[]{
        painterOrder[4],
        painterOrder[0],
        painterOrder[1],
        painterOrder[2],
        painterOrder[3],
    };
    // The same renderer keeps drawing across both extents, and back.
    for (const uint32 factor : {1U, 2U, 1U})
    {
        INFO("factor " << factor);
        const uint32 width = SMALL_WIDTH * factor;
        const uint32 height = SMALL_HEIGHT * factor;
        const Image background = Capture(gpu, renderer, frame, {}, width, height);
        const Image actual = Capture(gpu, renderer, frame, submitted, width, height);
        CheckAgainstReference(actual, background, atlas, painterOrder, baseScale * factor);
        const sprites::SpriteReport& report = renderer.GetSpriteReport();
        CHECK(report.Quads == 5);
        CHECK(report.Runs == 2);
        CHECK(report.BatchBreaks == 1);
    }
    renderer.Reset();
}

TEST_CASE("A slot outside the atlas is rejected and the last sprites stay on screen",
          "[world-demo][renderer][gpu][sprites]")
{
    Gpu gpu;
    CreateHeadlessGpu(gpu, SMALL_WIDTH, SMALL_HEIGHT);
    FrameRenderer renderer;
    PrepareRenderer(gpu, ReadAtlas(GetBuiltinSpriteAtlas()), renderer);
    const RenderFrame frame = MakeFloorFrame();
    const sprites::WorldSprite drawn[]{MakeSprite(0, 0, 5, false, PLAYER_SPRITE_LAYER)};
    const Image before = Capture(gpu, renderer, frame, drawn, SMALL_WIDTH, SMALL_HEIGHT);
    const Image background = Capture(gpu, renderer, frame, {}, SMALL_WIDTH, SMALL_HEIGHT);
    CHECK(CountDifferences(before, background) > 0);
    REQUIRE(CountDifferences(Capture(gpu, renderer, frame, drawn, SMALL_WIDTH, SMALL_HEIGHT), before) == 0);

    const sprites::WorldSprite outside[]{MakeSprite(0.4F, 0, SHEET_FRAMES, false, PLAYER_SPRITE_LAYER)};
    CHECK(renderer.Update(frame, SMALL_WIDTH, SMALL_HEIGHT, nullptr, {}, outside) ==
          rhi::RasterStatus::InvalidDescription);
    rhi::SubmissionToken completion;
    REQUIRE(WaitFor(gpu, [&] { return renderer.Present(gpu.Surface, completion); }) == rhi::RasterStatus::Ready);
    REQUIRE(WaitFor(gpu, [&] { return rhi::GetStatus(gpu.Device, completion); }) == rhi::RasterStatus::Ready);
    ludus::graphics::renderer::ViewportFrame lease;
    ludus::graphics::renderer::ViewportImage texture;
    REQUIRE(WaitFor(gpu, [&] { return renderer.Acquire(lease, texture); }) == rhi::RasterStatus::Ready);
    Image after{ .Width = SMALL_WIDTH, .Height = SMALL_HEIGHT };
    REQUIRE(after.Pixels.TryResize(before.Pixels.GetSize()) == true);
    ReadTexture(gpu, texture.Texture, SMALL_WIDTH, SMALL_HEIGHT, after.Pixels.GetData());
    CHECK(CountDifferences(after, before) == 0);
    REQUIRE(renderer.Release(lease) == rhi::RasterStatus::Ready);
    renderer.Reset();
}

TEST_CASE("Trimmed and untrimmed cooks of the actor sheet draw identical pixels",
          "[world-demo][renderer][gpu][sprites]")
{
    // Rebuild the source sheet: the checked-in atlas only dropped transparent texels, and its alpha is 0 or 1.
    const sprite_atlas::SpriteAtlasView source = ReadAtlas(GetBuiltinSpriteAtlas());
    Array<uint8> sheet;
    REQUIRE(sheet.TryResize(static_cast<usize>(SHEET_FRAMES) * CELL * CELL * BYTES_PER_PIXEL) == true);
    for (uint32 slot = 0; slot < SHEET_FRAMES; ++slot)
    {
        for (uint32 row = 0; row < CELL; ++row)
        {
            for (uint32 column = 0; column < CELL; ++column)
            {
                const usize x = slot % SHEET_COLUMNS * CELL + column;
                const usize y = slot / SHEET_COLUMNS * CELL + row;
                uint8 texel[BYTES_PER_PIXEL]{};
                if (TryReadTexel(source, slot, column, row, texel) == true)
                {
                    for (usize channel = 0; channel < BYTES_PER_PIXEL; ++channel)
                    {
                        sheet[(y * SHEET_COLUMNS * CELL + x) * BYTES_PER_PIXEL + channel] = texel[channel];
                    }
                }
            }
        }
    }
    const sprite_atlas::SpriteClip clips[]{
        { .Name = "player", .FrameCount = SHEET_FRAMES, .FrameNanoseconds = 1, .IsLooping = true },
        { .Name = "guard", .FrameCount = SHEET_FRAMES, .FrameNanoseconds = 1, .IsLooping = true },
    };
    Image captures[2][2];
    sprites::SpriteReport reports[2][2];
    sprite_atlas::SpriteCookReport cooks[2];
    for (const usize variant : {usize{0}, usize{1}})
    {
        Array<uint8> bytes;
        sprite_atlas::SpriteAtlasDiagnostic diagnostic;
        REQUIRE(sprite_atlas::CookSpriteAtlas(
                    {
                        .Width = SHEET_COLUMNS * CELL,
                        .Height = SHEET_ROWS * CELL,
                        .Texels = {sheet.GetData(), sheet.GetSize()},
                        .Columns = SHEET_COLUMNS,
                        .Rows = SHEET_ROWS,
                        .FrameCount = SHEET_FRAMES,
                    },
                    { .PivotX = CELL / 2, .PivotY = CELL / 2, .ShouldTrim = variant == 1, .Clips = clips },
                    bytes,
                    cooks[variant],
                    diagnostic) == sprite_atlas::SpriteAtlasStatus::Ok);
        Gpu gpu;
        CreateHeadlessGpu(gpu, SMALL_WIDTH, SMALL_HEIGHT);
        FrameRenderer renderer;
        PrepareRenderer(gpu, ReadAtlas({bytes.GetData(), bytes.GetSize()}), renderer);
        sprites::WorldSprite drawn[SHEET_FRAMES];
        for (uint32 slot = 0; slot < SHEET_FRAMES; ++slot)
        {
            // Every slot once, alternately mirrored, partly overlapping and at fractional positions.
            drawn[slot] = MakeSprite(-1.41F + 0.53F * static_cast<float32>(slot),
                                     slot % 2 == 0 ? 0.37F : -0.29F,
                                     slot,
                                     slot % 2 == 1,
                                     slot % 2 == 0 ? GUARD_SPRITE_LAYER : PLAYER_SPRITE_LAYER);
        }
        for (const uint32 factor : {1U, 2U})
        {
            captures[variant][factor - 1] =
                Capture(gpu, renderer, MakeFloorFrame(), drawn, SMALL_WIDTH * factor, SMALL_HEIGHT * factor);
            reports[variant][factor - 1] = renderer.GetSpriteReport();
        }
        renderer.Reset();
    }
    for (usize scale = 0; scale < 2; ++scale)
    {
        CHECK(CountDifferences(captures[0][scale], captures[1][scale]) == 0);
        CHECK(reports[0][scale].Runs == reports[1][scale].Runs);
        CHECK(reports[1][scale].Fragments < reports[0][scale].Fragments);
        for (usize variant = 0; variant < 2; ++variant)
        {
            const sprite_atlas::SpriteCookReport& cook = cooks[variant];
            WARN((variant == 0 ? "untrimmed" : "trimmed")
                 << " scale " << scale + 1 << ": pages " << cook.PageCount << ", page texels " << cook.PageTexels
                 << ", with gutters " << cook.PaddedTexels << ", batch breaks " << reports[variant][scale].BatchBreaks
                 << ", fragments " << reports[variant][scale].Fragments);
        }
    }
    CHECK(cooks[1].PageTexels < cooks[0].PageTexels);
}
