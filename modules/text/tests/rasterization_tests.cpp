// Grayscale rasterization tests (requirement T07): coverage range, top-down
// tightly-packed normalization, zero-area glyphs with valid metrics, negative
// bearings, and borrowed-scratch lifetime.

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/text/font_system.h>

#include "fixture_support.h"
#include "internal/raster_layout.h"

#include <catch2/catch_test_macros.hpp>

#include <string_view>

using namespace ludus::text;
using ludus::text::test::LatinFont;
using ludus::text::test::LoadFixtureFont;

namespace
{
struct SystemGuard
{
    FontSystem* System = nullptr;
    SystemGuard()
    {
        REQUIRE(IsOk(CreateFontSystem(FontSystemConfig{}, &System)));
    }
    ~SystemGuard()
    {
        (void)DestroyFontSystem(System);
    }
};

FontId LoadFixture(FontSystem* system, const char* file)
{
    const ludus::foundation::Array<ludus::foundation::uint8> bytes = LoadFixtureFont(file);
    REQUIRE(bytes.IsEmpty() == false);
    FontId font;
    REQUIRE(IsOk(LoadFont(system, bytes, 0, &font)));
    return font;
}

// Shape a single character and return its glyph id.
ludus::foundation::uint32 GlyphOf(FontSystem* system, FontId font, const char* ch)
{
    LayoutId layout;
    REQUIRE(IsOk(ShapeLatin(system, font, ch, 48, &layout)));
    LayoutView view;
    REQUIRE(IsOk(GetLayout(system, layout, &view)));
    REQUIRE(view.Glyphs.size() == 1);
    const auto id = view.Glyphs[0].GlyphId;
    (void)DestroyLayout(system, layout);
    return id;
}

/// Summed coverage and pen advance of one shaped word.
struct WeightSample final
{
    ludus::foundation::uint64 Ink = 0;
    float32 Advance = 0;
};

// Load one named instance, shape text with it and total what it draws.
WeightSample MeasureInstance(FontSystem* system,
                             const char* file,
                             uint16 namedInstance,
                             std::string_view text,
                             const RunSpec& runSpec)
{
    const ludus::foundation::Array<ludus::foundation::uint8> bytes = LoadFixtureFont(file);
    REQUIRE(bytes.IsEmpty() == false);
    FontId font;
    REQUIRE(LoadFont(system, bytes, MakeNamedInstanceIndex(0, namedInstance), &font) == Status::Ok);
    LayoutId layout;
    REQUIRE(ShapeRun(system, font, text, runSpec, &layout) == Status::Ok);
    LayoutView view;
    REQUIRE(GetLayout(system, layout, &view) == Status::Ok);
    REQUIRE(view.Metrics.MissingGlyphCount == 0);
    WeightSample sample{ .Advance = view.Metrics.AdvanceX };
    for (const ShapedGlyph& glyph : view.Glyphs)
    {
        GlyphBitmap bitmap;
        REQUIRE(RasterizeGlyph(system, font, view.PixelHeight, glyph.GlyphId, &bitmap) == Status::Ok);
        for (const ludus::foundation::uint8 coverage : bitmap.Coverage)
        {
            sample.Ink += coverage;
        }
    }
    return sample;
}
} // namespace

TEST_CASE("A letter rasterizes to tightly packed coverage in range", "[text][raster]")
{
    SystemGuard guard;
    FontId font = LoadFixture(guard.System, LatinFont());
    const auto glyph = GlyphOf(guard.System, font, "A");

    GlyphBitmap bmp;
    REQUIRE(IsOk(RasterizeGlyph(guard.System, font, 48, glyph, &bmp)));
    CHECK(bmp.Width > 0);
    CHECK(bmp.Height > 0);
    CHECK(bmp.Coverage.size() == static_cast<std::size_t>(bmp.Width) * bmp.Height);
    CHECK(bmp.BearingTop > 0); // 'A' sits above the baseline

    bool anyInk = false;
    bool anyEmpty = false;
    for (auto v : bmp.Coverage)
    {
        anyInk = anyInk || v > 0;
        anyEmpty = anyEmpty || v == 0;
    }
    CHECK(anyInk);   // actual coverage present
    CHECK(anyEmpty); // corners of 'A' are transparent
}

TEST_CASE("Space is a zero-area glyph with no coverage", "[text][raster]")
{
    SystemGuard guard;
    FontId font = LoadFixture(guard.System, LatinFont());
    const auto glyph = GlyphOf(guard.System, font, " ");

    GlyphBitmap bmp;
    REQUIRE(IsOk(RasterizeGlyph(guard.System, font, 48, glyph, &bmp)));
    CHECK(bmp.Width == 0);
    CHECK(bmp.Height == 0);
    CHECK(bmp.Coverage.empty());
}

TEST_CASE("Rasterizing an invalid font handle fails", "[text][raster]")
{
    SystemGuard guard;
    GlyphBitmap bmp;
    CHECK(RasterizeGlyph(guard.System, FontId{}, 48, 1, &bmp) == Status::InvalidHandle);
}

TEST_CASE("Rasterization pixel height is validated", "[text][raster]")
{
    SystemGuard guard;
    FontId font = LoadFixture(guard.System, LatinFont());
    GlyphBitmap bmp;
    CHECK(RasterizeGlyph(guard.System, font, 0, 1, &bmp) == Status::InvalidArgument);
    CHECK(RasterizeGlyph(guard.System, font, 300, 1, &bmp) == Status::InvalidArgument);
}

TEST_CASE("Scratch is only valid until the next raster call", "[text][raster]")
{
    SystemGuard guard;
    FontId font = LoadFixture(guard.System, LatinFont());
    const auto a = GlyphOf(guard.System, font, "A");
    const auto b = GlyphOf(guard.System, font, "B");

    GlyphBitmap first;
    REQUIRE(IsOk(RasterizeGlyph(guard.System, font, 48, a, &first)));
    // Copy immediately, as the contract requires.
    const ludus::foundation::Array<ludus::foundation::uint8> copy =
        ludus::foundation::Array<ludus::foundation::uint8>::FromRange(
            ludus::foundation::MakeBorrowedView(first.Coverage));

    GlyphBitmap second;
    REQUIRE(IsOk(RasterizeGlyph(guard.System, font, 48, b, &second)));
    // The copy is still intact and independent of the second raster.
    CHECK(copy.size() == static_cast<std::size_t>(first.Width) * first.Height);
}

TEST_CASE("raster layout checks signed pitch and byte extents before allocation", "[primitive][text][raster]")
{
    using namespace ludus::foundation;
    internal::RasterLayout layout{99, 98};
    REQUIRE(internal::TryRasterLayout({ .Width = 3, .Height = 2, .Pitch = 4 }, layout) == Status::Ok);
    REQUIRE(layout.Pitch == 4);
    REQUIRE(layout.CoverageBytes == 6);
    REQUIRE(internal::TryRasterLayout({ .Width = 3, .Height = 2, .Pitch = -4 }, layout) == Status::Ok);
    REQUIRE(layout.Pitch == 4);
    REQUIRE(layout.CoverageBytes == 6);
    REQUIRE(internal::TryRasterLayout({ .Width = 3, .Height = 2, .Pitch = 2 }, layout) == Status::BackendFailure);
    REQUIRE(layout.Pitch == 4);
    REQUIRE(layout.CoverageBytes == 6);
    constexpr int32 minPitch = -int32{2147483647} - 1;
    REQUIRE(internal::TryRasterLayout({ .Width = 1, .Height = 1, .Pitch = minPitch }, layout) == Status::Ok);
    REQUIRE(layout.Pitch == uint64{2147483648});
    REQUIRE(layout.CoverageBytes == 1);
    const auto extremeStatus = internal::TryRasterLayout(
        {
            .Width = 1,
            .Height = ~uint32{0},
            .Pitch = minPitch,
        },
        layout);
    if constexpr (sizeof(usize) == 4)
    {
        REQUIRE(extremeStatus == Status::ResourceLimit);
        REQUIRE(layout.CoverageBytes == 1);
    }
    else
    {
        REQUIRE(extremeStatus == Status::Ok);
        REQUIRE(layout.CoverageBytes == ~uint32{0});
    }
    REQUIRE(internal::TryRasterLayout({ .Width = 0, .Height = ~uint32{0}, .Pitch = minPitch }, layout) == Status::Ok);
    REQUIRE(layout.Pitch == 0);
    REQUIRE(layout.CoverageBytes == 0);
}

TEST_CASE("A named instance selects a variable font's weight for shaping and coverage", "[text][raster][variable]")
{
    // One-based positions in the instance list that both Noto variable fixtures share.
    constexpr uint16 REGULAR_INSTANCE = 4;
    constexpr uint16 BOLD_INSTANCE = 7;
    constexpr uint16 MISSING_INSTANCE = 10;
    constexpr char HEBREW_FONT[] = "NotoSansHebrew-VF.ttf";
    constexpr char THAI_FONT[] = "NotoSansThai-VF.ttf";
    const RunSpec hebrew
    {
        .PixelHeight = 16,
        .TextDirection = Direction::RightToLeft,
        .Script = {'H', 'e', 'b', 'r'},
        .Language = {'h', 'e', '\0'},
        .LanguageTag = {},
    };
    const RunSpec thai
    {
        .PixelHeight = 16,
        .TextDirection = Direction::LeftToRight,
        .Script = {'T', 'h', 'a', 'i'},
        .Language = {'t', 'h', '\0'},
        .LanguageTag = {},
    };
    SystemGuard guard;

    // Hebrew's default is Thin. Alternating the loaded instances must not leak one weight into another.
    const WeightSample hebrewDefault = MeasureInstance(guard.System, HEBREW_FONT, 0, "שלום", hebrew);
    const WeightSample hebrewBold = MeasureInstance(guard.System, HEBREW_FONT, BOLD_INSTANCE, "שלום", hebrew);
    const WeightSample hebrewRegular = MeasureInstance(guard.System, HEBREW_FONT, REGULAR_INSTANCE, "שלום", hebrew);
    CHECK(hebrewRegular.Ink > 2 * hebrewDefault.Ink);
    CHECK(hebrewBold.Ink > hebrewRegular.Ink);
    CHECK(hebrewRegular.Advance > hebrewDefault.Advance);
    CHECK(hebrewBold.Advance > hebrewRegular.Advance);

    // Thai's default is Regular, so naming Regular keeps the same coverage.
    const WeightSample thaiDefault = MeasureInstance(guard.System, THAI_FONT, 0, "สวัสดี", thai);
    const WeightSample thaiRegular = MeasureInstance(guard.System, THAI_FONT, REGULAR_INSTANCE, "สวัสดี", thai);
    CHECK(thaiRegular.Ink == thaiDefault.Ink);

    const ludus::foundation::Array<ludus::foundation::uint8> variable = LoadFixtureFont(HEBREW_FONT);
    const ludus::foundation::Array<ludus::foundation::uint8> fixed = LoadFixtureFont(LatinFont());
    FontId font;
    CHECK(LoadFont(guard.System, variable, MakeNamedInstanceIndex(0, MISSING_INSTANCE), &font) ==
          Status::UnsupportedFont);
    CHECK(LoadFont(guard.System, fixed, MakeNamedInstanceIndex(0, 1), &font) == Status::UnsupportedFont);
    CHECK(LoadFont(guard.System, variable, MAX_FACE_INDEX + 1, &font) == Status::InvalidArgument);
    CHECK(font.IsValid() == false);
}

TEST_CASE("A named instance measures text the same whatever was shaped before it", "[text][raster][variable]")
{
    constexpr uint16 REGULAR_INSTANCE = 4;
    constexpr uint16 BOLD_INSTANCE = 7;
    constexpr uint32 MEASURED_PIXEL_HEIGHT = 200;
    constexpr uint32 OTHER_PIXEL_HEIGHT = 100;
    constexpr char TEXT[] = "שלום";
    const ludus::foundation::Array<ludus::foundation::uint8> bytes = LoadFixtureFont("NotoSansHebrew-VF.ttf");
    REQUIRE(bytes.IsEmpty() == false);
    RunSpec spec
    {
        .PixelHeight = MEASURED_PIXEL_HEIGHT,
        .TextDirection = Direction::RightToLeft,
        .Script = {'H', 'e', 'b', 'r'},
        .Language = {'h', 'e', '\0'},
        .LanguageTag = {},
    };
    for (const uint16 instance : {uint16{0}, REGULAR_INSTANCE, BOLD_INSTANCE})
    {
        CAPTURE(instance);
        SystemGuard guard;
        FontId font;
        REQUIRE(LoadFont(guard.System, bytes, MakeNamedInstanceIndex(0, instance), &font) == Status::Ok);

        LayoutId first;
        LayoutId other;
        LayoutId repeated;
        spec.PixelHeight = MEASURED_PIXEL_HEIGHT;
        REQUIRE(ShapeRun(guard.System, font, TEXT, spec, &first) == Status::Ok);
        // Another size drops the shaper's cached advances, so the repeat measures every glyph again.
        spec.PixelHeight = OTHER_PIXEL_HEIGHT;
        REQUIRE(ShapeRun(guard.System, font, TEXT, spec, &other) == Status::Ok);
        spec.PixelHeight = MEASURED_PIXEL_HEIGHT;
        REQUIRE(ShapeRun(guard.System, font, TEXT, spec, &repeated) == Status::Ok);

        LayoutView firstView;
        LayoutView repeatedView;
        REQUIRE(GetLayout(guard.System, first, &firstView) == Status::Ok);
        REQUIRE(GetLayout(guard.System, repeated, &repeatedView) == Status::Ok);
        REQUIRE(firstView.Glyphs.size() == repeatedView.Glyphs.size());
        for (usize i = 0; i < firstView.Glyphs.size(); ++i)
        {
            CAPTURE(i);
            CHECK(firstView.Glyphs[i].XAdvance == repeatedView.Glyphs[i].XAdvance);
        }
    }
}
