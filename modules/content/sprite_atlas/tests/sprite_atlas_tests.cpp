#include <ludus/content/sprite_atlas/sprite_atlas_writer.h>

#include <ludus/foundation/base/byte_order.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::sprite_atlas;
namespace format = ludus::content::sprite_format;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::uint16;

constexpr uint32 COLUMNS = 3;
constexpr uint32 ROWS = 2;
constexpr uint32 FRAME_COUNT = COLUMNS * ROWS;
constexpr uint32 CELL_EXTENT = 8;
constexpr uint64 FRAME_NANOSECONDS = 100;
constexpr uint8 OPAQUE = 255;

/// Six cells, each one flat colour over a rectangle that differs per slot, transparent red elsewhere.
Array<uint8> MakeSheet()
{
    Array<uint8> texels;
    REQUIRE(texels.TryResize(usize{COLUMNS} * ROWS * CELL_EXTENT * CELL_EXTENT * format::TEXEL_BYTES, uint8{0}));
    for (uint32 y = 0; y < ROWS * CELL_EXTENT; ++y)
    {
        for (uint32 x = 0; x < COLUMNS * CELL_EXTENT; ++x)
        {
            const uint32 slot = y / CELL_EXTENT * COLUMNS + x / CELL_EXTENT;
            const uint32 cellX = x % CELL_EXTENT;
            const uint32 cellY = y % CELL_EXTENT;
            const bool isVisible = cellX >= 1 && cellX < 3 + slot % 4 && cellY >= 2 && cellY < 5;
            uint8* texel = &texels[(usize{y} * COLUMNS * CELL_EXTENT + x) * format::TEXEL_BYTES];
            texel[0] = isVisible == true ? static_cast<uint8>(40 * slot) : OPAQUE;
            texel[1] = isVisible == true ? static_cast<uint8>(200 - 20 * slot) : 0;
            texel[3] = isVisible == true ? OPAQUE : 0;
        }
    }
    return texels;
}

SpriteSheet Describe(const Array<uint8>& texels)
{
    return
    {
        .Width = COLUMNS * CELL_EXTENT,
        .Height = ROWS * CELL_EXTENT,
        .Texels = texels,
        .Columns = COLUMNS,
        .Rows = ROWS,
        .FrameCount = FRAME_COUNT,
    };
}

const SpriteClip CLIPS[]{
    {
        .Name = "walk",
        .FirstFrame = 0,
        .FrameCount = FRAME_COUNT,
        .FrameNanoseconds = FRAME_NANOSECONDS,
        .IsLooping = true,
    },
    {
        .Name = "fall",
        .FirstFrame = 4,
        .FrameCount = 2,
        .FrameNanoseconds = FRAME_NANOSECONDS,
    },
};

Array<uint8> Cook(const SpriteCookOptions& options, SpriteCookReport& outReport)
{
    const Array<uint8> texels = MakeSheet();
    Array<uint8> bytes;
    SpriteAtlasDiagnostic diagnostic;
    REQUIRE(CookSpriteAtlas(Describe(texels), options, bytes, outReport, diagnostic) == SpriteAtlasStatus::Ok);
    return bytes;
}

SpriteAtlasView Read(const Array<uint8>& bytes)
{
    SpriteAtlasView view;
    SpriteAtlasDiagnostic diagnostic;
    REQUIRE(ReadSpriteAtlas(bytes, view, diagnostic) == SpriteAtlasStatus::Ok);
    return view;
}

template <typename ValueType>
void Patch(Array<uint8>& inoutBytes, usize offset, ValueType value)
{
    REQUIRE(
        ludus::foundation::TryWriteLittleEndian(value, BorrowedView<uint8>{&inoutBytes[offset], sizeof(ValueType)}));
}

SpriteAtlasStatus Reject(const Array<uint8>& bytes, SpriteAtlasDiagnostic& outDiagnostic)
{
    SpriteAtlasView view;
    const SpriteAtlasStatus status = ReadSpriteAtlas(bytes, view, outDiagnostic);
    CHECK(view.IsValid() == false);
    CHECK(outDiagnostic.Status == status);
    return status;
}
} // namespace

TEST_CASE("A cooked sheet keeps row-major slots, trimmed offsets and extruded gutters", "[content][sprites]")
{
    SpriteCookReport report;
    const Array<uint8> bytes = Cook({ .PivotX = 4, .PivotY = 8, .GutterTexels = 2, .Clips = CLIPS }, report);
    const SpriteAtlasView atlas = Read(bytes);
    CHECK(atlas.GetInfo().IsTrimmed == true);
    CHECK(atlas.GetInfo().FrameCount == FRAME_COUNT);
    REQUIRE(atlas.GetInfo().PageCount == 1);
    const SpritePage page = atlas.GetPage(0);
    for (uint32 slot = 0; slot < FRAME_COUNT; ++slot)
    {
        INFO("slot " << slot);
        SpriteFrame frame;
        SpriteAtlasDiagnostic diagnostic;
        REQUIRE(atlas.TryGetFrame(slot, frame, diagnostic) == SpriteAtlasStatus::Ok);
        CHECK(frame.OffsetX == 1);
        CHECK(frame.OffsetY == 2);
        CHECK(frame.Width == 2 + slot % 4);
        CHECK(frame.Height == 3);
        // The rectangle and its whole gutter hold this slot's colour and never a neighbour's.
        for (uint32 y = frame.Y - 2; y < frame.Y + frame.Height + 2; ++y)
        {
            for (uint32 x = frame.X - 2; x < frame.X + frame.Width + 2; ++x)
            {
                const uint8* texel = &page.Texels[(usize{y} * page.Width + x) * format::TEXEL_BYTES];
                CHECK(texel[0] == 40 * slot);
                CHECK(texel[1] == 200 - 20 * slot);
                CHECK(texel[3] == OPAQUE);
            }
        }
    }
    CHECK(report.VisibleTexels == report.FrameTexels);
    CHECK(report.PaddedTexels <= report.PageTexels);
}

TEST_CASE("Trimming shrinks the page and a linear atlas keeps its transparent neighbours", "[content][sprites]")
{
    SpriteCookReport whole;
    SpriteCookReport nearest;
    SpriteCookReport linear;
    const Array<uint8> wholeBytes = Cook({ .ShouldTrim = false }, whole);
    (void)Cook({}, nearest);
    const Array<uint8> linearBytes = Cook({ .IsLinear = true }, linear);
    CHECK(whole.FrameTexels == uint64{FRAME_COUNT} * CELL_EXTENT * CELL_EXTENT);
    CHECK(nearest.FrameTexels < linear.FrameTexels);
    CHECK(linear.FrameTexels < whole.FrameTexels);
    CHECK(nearest.PageTexels < linear.PageTexels);
    CHECK(linear.PageTexels < whole.PageTexels);

    SpriteFrame frame;
    SpriteAtlasDiagnostic diagnostic;
    REQUIRE(Read(linearBytes).TryGetFrame(0, frame, diagnostic) == SpriteAtlasStatus::Ok);
    CHECK(frame.OffsetX == 0);
    CHECK(frame.OffsetY == 1);
    CHECK(frame.Width == 4);
    CHECK(frame.Height == 5);
    // Hidden colour under zero coverage is gone, so a filtered edge cannot show it.
    const SpritePage page = Read(wholeBytes).GetPage(0);
    REQUIRE(Read(wholeBytes).TryGetFrame(0, frame, diagnostic) == SpriteAtlasStatus::Ok);
    const uint8* corner = &page.Texels[(usize{frame.Y} * page.Width + frame.X) * format::TEXEL_BYTES];
    CHECK(corner[0] == 0);
    CHECK(corner[3] == 0);
}

TEST_CASE("Sprite cooking is deterministic and premultiplies partial coverage in linear light", "[content][sprites]")
{
    SpriteCookReport report;
    CHECK(Cook({ .Clips = CLIPS }, report) == Cook({ .Clips = CLIPS }, report));

    const uint8 texel[]{255, 128, 0, 128};
    Array<uint8> bytes;
    SpriteAtlasDiagnostic diagnostic;
    REQUIRE(CookSpriteAtlas({ .Width = 1, .Height = 1, .Texels = texel, .Columns = 1, .Rows = 1, .FrameCount = 1 },
                            {},
                            bytes,
                            report,
                            diagnostic) == SpriteAtlasStatus::Ok);
    const SpritePage page = Read(bytes).GetPage(0);
    // sRGB(1 * 128/255) = 188.0 and sRGB(0.2159 * 128/255) = 93.3 of 255.
    CHECK(page.Texels[0] == 188);
    CHECK(page.Texels[1] == 93);
    CHECK(page.Texels[2] == 0);
    CHECK(page.Texels[3] == 128);
}

TEST_CASE("A small page extent spreads frames over pages without losing one", "[content][sprites]")
{
    SpriteCookReport report;
    const Array<uint8> bytes = Cook({ .MaxPageExtent = 20, .ShouldTrim = false }, report);
    const SpriteAtlasView atlas = Read(bytes);
    CHECK(report.PageCount == 2);
    CHECK(atlas.GetInfo().PageCount == 2);
    uint32 onSecondPage = 0;
    for (uint32 slot = 0; slot < FRAME_COUNT; ++slot)
    {
        SpriteFrame frame;
        SpriteAtlasDiagnostic diagnostic;
        REQUIRE(atlas.TryGetFrame(slot, frame, diagnostic) == SpriteAtlasStatus::Ok);
        const SpritePage page = atlas.GetPage(frame.Page);
        const uint32 row = frame.Y + 3;
        const uint8* texel = &page.Texels[(usize{row} * page.Width + frame.X + 1) * format::TEXEL_BYTES];
        CHECK(texel[0] == 40 * slot);
        onSecondPage += frame.Page;
    }
    CHECK(onSecondPage == 2);
}

TEST_CASE("Clips choose frames from elapsed time and only looping clips return to the start", "[content][sprites]")
{
    SpriteCookReport report;
    const Array<uint8> bytes = Cook({ .Clips = CLIPS }, report);
    const SpriteAtlasView atlas = Read(bytes);
    SpriteClip walk;
    SpriteClip fall;
    REQUIRE(atlas.TryFindClip("walk", walk) == SpriteAtlasStatus::Ok);
    REQUIRE(atlas.TryFindClip("fall", fall) == SpriteAtlasStatus::Ok);
    CHECK(atlas.TryFindClip("jump", walk) == SpriteAtlasStatus::ClipUnavailable);
    CHECK(GetClipFrame(walk, 0) == 0);
    CHECK(GetClipFrame(walk, FRAME_NANOSECONDS - 1) == 0);
    CHECK(GetClipFrame(walk, 2 * FRAME_NANOSECONDS) == 2);
    CHECK(GetClipFrame(walk, 3 * FRAME_NANOSECONDS) == 3);
    CHECK(GetClipFrame(walk, 5 * FRAME_NANOSECONDS) == 5);
    CHECK(GetClipFrame(walk, 6 * FRAME_NANOSECONDS) == 0);
    CHECK(GetClipFrame(fall, 0) == 4);
    CHECK(GetClipFrame(fall, 60 * FRAME_NANOSECONDS) == 5);

    SpriteFrame frame{ .X = 77 };
    SpriteAtlasDiagnostic diagnostic;
    CHECK(atlas.TryGetFrame(FRAME_COUNT, frame, diagnostic) == SpriteAtlasStatus::FrameUnavailable);
    CHECK(frame.X == 77);
    SpriteMessage message;
    DescribeSpriteAtlasProblem(diagnostic, message);
    CHECK(message.GetView().starts_with("Sprite frame 6 is outside the atlas, which has frames 0 to 5.") == true);
}

TEST_CASE("The cook rejects frames, clips and pages outside their limits", "[content][sprites]")
{
    const Array<uint8> texels = MakeSheet();
    Array<uint8> bytes;
    SpriteCookReport report;
    SpriteAtlasDiagnostic diagnostic;
    SpriteSheet sheet = Describe(texels);
    CHECK(CookSpriteAtlas(sheet, { .MaxPageExtent = format::MAX_PAGE_EXTENT + 1 }, bytes, report, diagnostic) ==
          SpriteAtlasStatus::OversizedPage);
    CHECK(CookSpriteAtlas(sheet, { .MaxPageExtent = CELL_EXTENT }, bytes, report, diagnostic) ==
          SpriteAtlasStatus::OversizedPage);
    const SpriteClip past[]{
    {
        .Name = "past",
        .FirstFrame = 5,
        .FrameCount = 2,
        .FrameNanoseconds = 1,
    }};
    CHECK(CookSpriteAtlas(sheet, { .Clips = past }, bytes, report, diagnostic) == SpriteAtlasStatus::FrameUnavailable);
    CHECK(diagnostic.Value == FRAME_COUNT);
    CHECK(CookSpriteAtlas(sheet, { .PivotX = CELL_EXTENT + 1 }, bytes, report, diagnostic) ==
          SpriteAtlasStatus::InvalidArgument);
    sheet.FrameCount = FRAME_COUNT + 1;
    CHECK(CookSpriteAtlas(sheet, {}, bytes, report, diagnostic) == SpriteAtlasStatus::FrameUnavailable);
    sheet = Describe(texels);
    sheet.Columns = 5;
    CHECK(CookSpriteAtlas(sheet, {}, bytes, report, diagnostic) == SpriteAtlasStatus::InvalidArgument);
    CHECK(bytes.IsEmpty() == true);
}

TEST_CASE("The reader rejects damaged atlases without publishing a view", "[content][sprites]")
{
    SpriteCookReport report;
    const Array<uint8> valid = Cook({ .Clips = CLIPS }, report);
    const usize frames = format::HEADER_BYTES + format::PAGE_RECORD_BYTES;
    SpriteAtlasDiagnostic diagnostic;
    SpriteMessage message;

    Array<uint8> bytes = valid;
    Patch(bytes, format::HEADER_BYTES + format::PAGE_WIDTH_FIELD, uint32{4096});
    CHECK(Reject(bytes, diagnostic) == SpriteAtlasStatus::OversizedPage);
    DescribeSpriteAtlasProblem(diagnostic, message);
    CHECK(message.GetView().find("4096 texels on its longer side; the limit is 2048") != std::string_view::npos);

    bytes = valid;
    Patch(bytes, frames + format::FRAME_X_FIELD, uint16{2000});
    CHECK(Reject(bytes, diagnostic) == SpriteAtlasStatus::FrameOutsidePage);
    CHECK(diagnostic.Index == 0);

    bytes = valid;
    Patch(bytes, frames + format::FRAME_PAGE_FIELD, uint16{1});
    CHECK(Reject(bytes, diagnostic) == SpriteAtlasStatus::FrameOutsidePage);

    // A frame moved onto another would sample its neighbour.
    bytes = valid;
    for (usize i = 0; i < format::FRAME_RECORD_BYTES; ++i)
    {
        bytes[frames + format::FRAME_RECORD_BYTES + i] = bytes[frames + i];
    }
    CHECK(Reject(bytes, diagnostic) == SpriteAtlasStatus::Malformed);

    bytes = valid;
    Patch(bytes, format::FORMAT_VERSION_OFFSET, uint32{2});
    CHECK(Reject(bytes, diagnostic) == SpriteAtlasStatus::UnsupportedVersion);

    bytes = valid;
    Patch(bytes, format::NORMAL_PAGE_COUNT_OFFSET, uint32{1});
    CHECK(Reject(bytes, diagnostic) == SpriteAtlasStatus::Malformed);

    // Every truncation fails, including ones inside a table.
    for (usize size = 1; size < valid.GetSize(); size += 7)
    {
        SpriteAtlasView view;
        CHECK(ReadSpriteAtlas(BorrowedView<const uint8>{valid.GetData(), size}, view, diagnostic) !=
              SpriteAtlasStatus::Ok);
    }
}
