// Native and browser acceptance share this production Text consumer.
#include <ludus/text/paragraph.h>

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/unicode/unicode.hpp>

#include "fixture_support.h"

#include <cstdio>
#include <string_view>

#ifdef __EMSCRIPTEN__
#    include <emscripten.h>
#endif

namespace
{
using namespace ludus::foundation;
using namespace ludus::text;
namespace unicode = ludus::foundation::unicode;

constexpr usize FONT_COUNT = 6;
constexpr usize IMAGE_WIDTH = 360;
constexpr usize ROW_HEIGHT = 150;
constexpr uint32 TEXT_HEIGHT = 22;
constexpr float32 THAI_WIDTH = 55;
constexpr float32 NARROW_WIDTH = 1;
constexpr float32 LEFT_MARGIN = 10;
using FontStack = core::StaticArray<FontId, FONT_COUNT>;
using FontNames = core::StaticArray<const char*, FONT_COUNT>;
constexpr FontNames FONT_NAMES{{
    "NotoSans-Regular.ttf",
    "NotoSansArabic-Regular.ttf",
    "NotoSansKR-Subset-Regular.ttf",
    "NotoSansHebrew-VF.ttf",
    "NotoSansDevanagari-VF.ttf",
    "NotoSansThai-VF.ttf",
}};
constexpr usize ARABIC_FACE = 1;
constexpr usize HEBREW_FACE = 3;

struct Sample final
{
    const char* Name;
    std::string_view Text;
    std::string_view Locale;
    float32 WrapWidth{};
};

constexpr usize SAMPLE_COUNT = 6;
constexpr core::StaticArray<Sample, SAMPLE_COUNT> SAMPLES{{
    {"Latin and combining marks", "Cafe\u0301 \u00e9tendu", "fr-Latn-FR-u-nu-latn"},
    {"Arabic with isolated Latin and numbers", "سلام \u2066Ludus 12\u2069", "ar"},
    {"Hebrew with European digits", "א 12 ב", "he"},
    {"Devanagari conjunct with prebase mark", "शक्ति", "hi"},
    {"Thai dictionary wrapping", "ภาษาไทยภาษาไทย", "th", THAI_WIDTH},
    {"Korean Hangul", "한글", "ko"},
}};
constexpr usize IMAGE_HEIGHT = SAMPLE_COUNT * ROW_HEIGHT;
using Coverage = core::StaticArray<uint8, IMAGE_WIDTH * IMAGE_HEIGHT>;

#ifdef __EMSCRIPTEN__
EM_JS(bool, PresentCoverage, (const uint8* pixels, usize width, usize height, usize rows), {
    if (typeof document == "undefined")
    {
        return true;
    }
    const canvas = document.querySelector("canvas");
    if (canvas == null)
    {
        return false;
    }
    canvas.width = width;
    canvas.height = height;
    const context = canvas.getContext("2d");
    const frame = context.createImageData(width, height);
    for (let pixel = 0; pixel < width * height; ++pixel)
    {
        const ink = HEAPU8[pixels + pixel];
        frame.data[pixel * 4 + 3] = ink;
    }
    context.putImageData(frame, 0, 0);
    const presented = context.getImageData(0, 0, width, height).data;
    for (let row = 0; row < rows; ++row)
    {
        const first = row * width * height / rows;
        const limit = (row + 1) * width * height / rows;
        let hasInk = false;
        for (let pixel = first; pixel < limit; ++pixel)
        {
            if (presented[pixel * 4 + 3] != HEAPU8[pixels + pixel])
            {
                return false;
            }
            hasInk = hasInk || presented[pixel * 4 + 3] != 0;
        }
        if (hasInk == false)
        {
            return false;
        }
    }
    document.body.dataset.textResult = "pass";
    return true;
});
#endif

[[nodiscard]] bool Check(bool isPassed, const char* description) noexcept
{
    if (isPassed == false)
    {
        std::fprintf(stderr, "Paragraph acceptance failed: %s\n", description);
    }
    return isPassed;
}

[[nodiscard]] bool LoadFonts(FontSystem& inoutSystem, FontStack& outFonts)
{
    for (usize index = 0; index < FONT_NAMES.GetSize(); ++index)
    {
        const Array<uint8> bytes = ludus::text::test::LoadFixtureFont(FONT_NAMES[index]);
        if (Check(LoadFont(&inoutSystem, MakeSpan(bytes), 0, &outFonts[index]) == Status::Ok, FONT_NAMES[index]) ==
            false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool DrawRun(FontSystem& inoutSystem,
                           const LayoutView& view,
                           float32 start,
                           float32 baseline,
                           usize row,
                           Coverage& inoutCoverage) noexcept
{
    int32 pen = 0;
    bool hasInk = false;
    for (const ShapedGlyph& glyph : view.Glyphs)
    {
        GlyphBitmap bitmap;
        if (RasterizeGlyph(&inoutSystem, view.Font, view.PixelHeight, glyph.GlyphId, &bitmap) != Status::Ok)
        {
            return false;
        }
        const int32 left =
            static_cast<int32>(start) + bitmap.BearingLeft + (pen + glyph.XOffset) / ShapedGlyph::UNITS_PER_PIXEL;
        const int32 top =
            static_cast<int32>(baseline) - bitmap.BearingTop - glyph.YOffset / ShapedGlyph::UNITS_PER_PIXEL;
        for (uint32 y = 0; y < bitmap.Height; ++y)
        {
            for (uint32 x = 0; x < bitmap.Width; ++x)
            {
                const int32 pixelX = left + static_cast<int32>(x);
                const int32 pixelY = top + static_cast<int32>(y);
                if (pixelX < 0 || pixelX >= static_cast<int32>(IMAGE_WIDTH) || pixelY < 0 ||
                    pixelY >= static_cast<int32>(ROW_HEIGHT))
                {
                    return false;
                }
                const uint8 ink = bitmap.Coverage[static_cast<usize>(y) * bitmap.Width + x];
                uint8& pixel = inoutCoverage[(row * ROW_HEIGHT + static_cast<usize>(pixelY)) * IMAGE_WIDTH +
                                             static_cast<usize>(pixelX)];
                if (ink > pixel)
                {
                    pixel = ink;
                    hasInk = true;
                }
            }
        }
        pen += glyph.XAdvance;
    }
    // Empty ink is expected for runs containing only spacing or directional controls.
    return hasInk == true || view.Metrics.Ink.IsEmpty() == true;
}

[[nodiscard]] bool
DrawParagraph(FontSystem& inoutSystem, const ParagraphLayout& paragraph, usize row, Coverage& inoutCoverage) noexcept
{
    const BorrowedView<const ParagraphRun> runs = GetParagraphRuns(paragraph);
    for (const ParagraphLine& line : GetParagraphLines(paragraph))
    {
        for (usize index = line.FirstRun; index < line.FirstRun + line.RunCount; ++index)
        {
            const ParagraphRun& run = runs[index];
            LayoutView view;
            if (GetLayout(&inoutSystem, run.Layout, &view) != Status::Ok || view.Metrics.MissingGlyphCount != 0 ||
                DrawRun(inoutSystem, view, LEFT_MARGIN + run.OffsetX, line.BaselineY, row, inoutCoverage) == false)
            {
                return false;
            }
        }
    }
    for (usize index = row * ROW_HEIGHT * IMAGE_WIDTH; index < (row + 1) * ROW_HEIGHT * IMAGE_WIDTH; ++index)
    {
        if (inoutCoverage[index] != 0)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool CheckBidi(FontSystem& inoutSystem, const FontStack& fonts, const ParagraphLayout& paragraph) noexcept
{
    // UAX #9 (Unicode Consortium), examples W7 and L2:
    // https://unicode.org/reports/tr9/ . The European digits stay left-to-right
    // while their run moves between the two RTL runs, whose visual order reverses.
    const BorrowedView<const ParagraphRun> runs = GetParagraphRuns(paragraph);
    constexpr usize EXPECTED_RUNS = 3;
    if (runs.GetSize() != EXPECTED_RUNS || runs[0].SourceBegin <= runs[1].SourceBegin ||
        runs[1].SourceBegin <= runs[2].SourceBegin)
    {
        return false;
    }
    LayoutView left;
    LayoutView digits;
    LayoutView right;
    return GetLayout(&inoutSystem, runs[0].Layout, &left) == Status::Ok &&
           GetLayout(&inoutSystem, runs[1].Layout, &digits) == Status::Ok &&
           GetLayout(&inoutSystem, runs[2].Layout, &right) == Status::Ok && left.Font == fonts[HEBREW_FACE] &&
           right.Font == fonts[HEBREW_FACE] && digits.TextDirection == Direction::LeftToRight &&
           digits.SourceUtf8 == "12" && digits.Glyphs.size() == 2 && digits.Glyphs[0].Cluster == 0 &&
           digits.Glyphs[1].Cluster == 1;
}

[[nodiscard]] bool
CheckArabic(FontSystem& inoutSystem, const FontStack& fonts, const ParagraphLayout& paragraph) noexcept
{
    RunSpec spec;
    spec.PixelHeight = TEXT_HEIGHT;
    spec.TextDirection = Direction::RightToLeft;
    spec.Script[0] = 'A';
    spec.Script[1] = 'r';
    spec.Script[2] = 'a';
    spec.Script[3] = 'b';
    spec.LanguageTag = "ar";
    LayoutId isolated;
    if (ShapeRun(&inoutSystem, fonts[ARABIC_FACE], "س", spec, &isolated) != Status::Ok)
    {
        return false;
    }
    LayoutView isolatedView;
    const Status isolatedStatus = GetLayout(&inoutSystem, isolated, &isolatedView);
    const uint32 isolatedGlyph =
        isolatedStatus == Status::Ok && isolatedView.Glyphs.size() == 1 ? isolatedView.Glyphs[0].GlyphId : 0;
    if (DestroyLayout(&inoutSystem, isolated) != Status::Ok || isolatedGlyph == 0)
    {
        return false;
    }
    for (const ParagraphRun& run : GetParagraphRuns(paragraph))
    {
        LayoutView view;
        if (GetLayout(&inoutSystem, run.Layout, &view) != Status::Ok)
        {
            return false;
        }
        if (view.Font == fonts[ARABIC_FACE] && view.SourceUtf8.starts_with("سلام") == true)
        {
            for (const ShapedGlyph& glyph : view.Glyphs)
            {
                if (glyph.Cluster == 0 && glyph.GlyphId != isolatedGlyph)
                {
                    return view.TextDirection == Direction::RightToLeft;
                }
            }
        }
    }
    return false;
}

[[nodiscard]] bool CheckThai(const ParagraphLayout& paragraph) noexcept
{
    const BorrowedView<const ParagraphLine> lines = GetParagraphLines(paragraph);
    constexpr usize THAI_BYTE_LIMIT = std::string_view("ภาษา").size();
    return lines.GetSize() > 1 && lines[0].SourceEnd == THAI_BYTE_LIMIT && lines[1].SourceBegin == THAI_BYTE_LIMIT;
}

[[nodiscard]] bool CheckScaleAndEmojiBoundaries(FontSystem& inoutSystem, const FontStack& fonts)
{
    ParagraphSpec spec;
    spec.FontPolicy.Fonts = {fonts.GetData(), 1};
    spec.PixelHeight = TEXT_HEIGHT;
    const Sample& latin = SAMPLES[0];
    spec.Language = latin.Locale;
    Paragraph small;
    Paragraph large;
    if (Check(ShapeParagraph(inoutSystem, latin.Text, spec, small) == Status::Ok, "initial pixel size") == false)
    {
        return false;
    }
    const ParagraphLine initial = GetParagraphLines(*small)[0];
    spec.PixelHeight = TEXT_HEIGHT * 2;
    if (Check(ShapeParagraph(inoutSystem, latin.Text, spec, large) == Status::Ok &&
                  GetParagraphLines(*large)[0].AdvanceX > initial.AdvanceX &&
                  GetParagraphLines(*large)[0].Height > initial.Height &&
                  GetParagraphLines(*small)[0].AdvanceX == initial.AdvanceX,
              "scale change keeps the earlier layout intact") == false)
    {
        return false;
    }

    // UAX #29, GB11: do not divide the pictographs linked by a ZWJ at a line break.
    // The fixture deliberately uses the explicit missing-glyph policy for the outline font.
    spec.WrapWidth = NARROW_WIDTH;
    spec.FontPolicy.MissingGlyphs = MissingGlyphPolicy::UseNotdef;
    const std::string_view emoji = "a \U0001f469\u200d\U0001f52c b";
    if (Check(ShapeParagraph(inoutSystem, emoji, spec, small) == Status::Ok, "emoji grapheme layout") == false)
    {
        return false;
    }
    const BorrowedView<const ParagraphLine> lines = GetParagraphLines(*small);
    constexpr usize EXPECTED_LINES = 3;
    constexpr usize EMOJI_BEGIN = std::string_view("a ").size();
    return Check(lines.GetSize() == EXPECTED_LINES && lines[1].SourceBegin == EMOJI_BEGIN &&
                     lines[1].SourceEnd == emoji.size() - 1 && lines[2].SourceBegin == lines[1].SourceEnd,
                 "emoji ZWJ sequence stays on one line at a narrow width");
}

[[nodiscard]] bool CheckLayoutContracts(FontSystem& inoutSystem, const FontStack& fonts, Paragraph& inoutParagraph)
{
    ParagraphSpec spec;
    spec.FontPolicy.Fonts = {fonts.GetData(), 1};
    spec.WrapWidth = NARROW_WIDTH;
    const std::string_view text = "a\u0308\r\nb\u00a0c\n";
    if (Check(ShapeParagraph(inoutSystem, text, spec, inoutParagraph) == Status::Ok, "grapheme and hard breaks") ==
        false)
    {
        return false;
    }
    const BorrowedView<const ParagraphLine> lines = GetParagraphLines(*inoutParagraph);
    constexpr usize EXPECTED_LINES = 3;
    constexpr usize FIRST_LINE_END = std::string_view("a\u0308").size();
    constexpr usize SECOND_LINE_START = std::string_view("a\u0308\r\n").size();
    if (Check(lines.GetSize() == EXPECTED_LINES && lines[0].SourceEnd == FIRST_LINE_END &&
                  lines[1].SourceBegin == SECOND_LINE_START && lines[1].SourceEnd == text.size() - 1 &&
                  lines[2].RunCount == 0 && lines[2].SourceBegin == text.size() &&
                  lines[2].BaselineY > lines[1].BaselineY,
              "CRLF, NBSP, combining grapheme and trailing empty line") == false)
    {
        return false;
    }

    const FontSystemCounters counters = GetCounters(&inoutSystem);
    spec.Language =
        std::string_view("en-Latn-US-u-nu-latn!trailing").substr(0, std::string_view("en-Latn-US-u-nu-latn").size());
    if (Check(ShapeParagraph(inoutSystem, "a", spec, inoutParagraph) == Status::Ok, "counted provider locale") == false)
    {
        return false;
    }
    const ParagraphLayout* published = inoutParagraph.Get();
    const FontSystemCounters publishedCounters = GetCounters(&inoutSystem);
    spec.Language = "en-Latn-US-u-nu-latn!";
    const bool isInvalidLocaleRejected =
        ShapeParagraph(inoutSystem, "a", spec, inoutParagraph) == Status::InvalidArgument;
    spec.Language = "ar";
    const bool isMissingRejected =
        ShapeParagraph(inoutSystem, "a\nسلام", spec, inoutParagraph) == Status::UnsupportedFont;
    if (Check(isInvalidLocaleRejected == true && isMissingRejected == true && inoutParagraph.Get() == published &&
                  GetCounters(&inoutSystem).LiveLayouts == publishedCounters.LiveLayouts &&
                  GetCounters(&inoutSystem).RetainedGlyphRecords == publishedCounters.RetainedGlyphRecords &&
                  counters.LiveLayouts > publishedCounters.LiveLayouts,
              "failed update preserves published layout and releases staged runs") == false)
    {
        return false;
    }
    spec.FontPolicy.MissingGlyphs = MissingGlyphPolicy::UseNotdef;
    spec.WrapWidth = 0;
    if (Check(ShapeParagraph(inoutSystem, "سلام", spec, inoutParagraph) == Status::Ok, "explicit notdef policy") ==
        false)
    {
        return false;
    }
    LayoutView missing;
    return Check(GetLayout(&inoutSystem, GetParagraphRuns(*inoutParagraph)[0].Layout, &missing) == Status::Ok &&
                     missing.Metrics.MissingGlyphCount > 0 && DestroyFontSystem(&inoutSystem) == Status::Busy &&
                     UnloadFont(&inoutSystem, fonts[0]) == Status::Busy,
                 "missing glyph diagnostics and retained face lifetime");
}

[[nodiscard]] bool RunProbe(FontSystem& inoutSystem)
{
    FontStack fonts;
    if (LoadFonts(inoutSystem, fonts) == false)
    {
        return false;
    }
    Paragraph paragraph;
    ParagraphSpec spec;
    spec.FontPolicy.Fonts = {fonts.GetData(), fonts.GetSize()};
    if (Check(ShapeParagraph(inoutSystem, {}, spec, paragraph) == Status::NotReady, "Unicode host admission") ==
            false ||
        Check(unicode::InitializeUnicodeHost(GetSystemAllocationDomain()) == unicode::UnicodeStatus::Ok,
              "Unicode host") == false)
    {
        return false;
    }

    static Coverage coverage{};
    spec.PixelHeight = TEXT_HEIGHT;
    bool isPassed = true;
    for (usize row = 0; row < SAMPLES.GetSize(); ++row)
    {
        const Sample& sample = SAMPLES[row];
        spec.Language = sample.Locale;
        spec.WrapWidth = sample.WrapWidth;
        const Status status = ShapeParagraph(inoutSystem, sample.Text, spec, paragraph);
        if (status != Status::Ok)
        {
            std::fprintf(stderr, "ShapeParagraph returned %s for %s\n", ToString(status), sample.Name);
            isPassed = false;
            break;
        }
        bool hasExpectedLayout = true;
        if (sample.Locale == "ar")
        {
            hasExpectedLayout = CheckArabic(inoutSystem, fonts, *paragraph);
        }
        else if (sample.Locale == "he")
        {
            hasExpectedLayout = CheckBidi(inoutSystem, fonts, *paragraph);
        }
        else if (sample.Locale == "th")
        {
            hasExpectedLayout = CheckThai(*paragraph);
        }
        const bool hasCoverage = DrawParagraph(inoutSystem, *paragraph, row, coverage);
        if (Check(hasExpectedLayout == true, sample.Name) == false || Check(hasCoverage == true, sample.Name) == false)
        {
            isPassed = false;
            break;
        }
    }

    isPassed = isPassed == true && CheckLayoutContracts(inoutSystem, fonts, paragraph) == true &&
               CheckScaleAndEmojiBoundaries(inoutSystem, fonts) == true;
    isPassed = Check(unicode::ShutdownUnicodeHost() == unicode::UnicodeStatus::Ok, "Unicode teardown") == true &&
               isPassed == true;
    isPassed = Check(unicode::GetUnicodeAllocationStatistics().LiveBlocks == 0,
                     "Unicode teardown releases every allocation") == true &&
               isPassed == true;
#ifdef __EMSCRIPTEN__
    return isPassed == true && Check(PresentCoverage(coverage.GetData(), IMAGE_WIDTH, IMAGE_HEIGHT, SAMPLE_COUNT),
                                     "Canvas alpha readback") == true;
#else
    return isPassed;
#endif
}
} // namespace

int main()
{
    FontSystem* systemOrNull = nullptr;
    if (Check(CreateFontSystem({}, &systemOrNull) == Status::Ok, "FontSystem creation") == false)
    {
        return 1;
    }
    const bool isPassed = RunProbe(*systemOrNull);
    const bool isReleased = Check(DestroyFontSystem(systemOrNull) == Status::Ok, "FontSystem teardown");
    return isPassed == true && isReleased == true ? 0 : 1;
}
