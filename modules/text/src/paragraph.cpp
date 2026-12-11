#include <ludus/text/paragraph.h>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "internal/icu_host.hpp"
#include "internal/shape_range.h"
#include "internal/utf8.h"

#include <unicode/ubidi.h>
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/uscript.h>
#include <unicode/utf16.h>

#include <new>

namespace ludus::text
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::core::UniquePtr;
namespace unicode = foundation::unicode::detail;

void DestroyRuns(FontSystem& inoutSystem, BorrowedView<const ParagraphRun> runs) noexcept
{
    for (const ParagraphRun& run : runs)
    {
        LUDUS_CHECK(DestroyLayout(&inoutSystem, run.Layout) == Status::Ok);
    }
}
} // namespace

struct ParagraphLayout final
{
    explicit ParagraphLayout(FontSystem& inoutSystem) noexcept : System(inoutSystem)
    {
        internal::RetainParagraph(System);
    }

    ~ParagraphLayout() noexcept
    {
        DestroyRuns(System, {Runs.GetData(), Runs.GetSize()});
        internal::ReleaseParagraph(System);
    }

    FontSystem& System;
    Array<ParagraphLine> Lines;
    Array<ParagraphRun> Runs;
};

namespace
{
struct ReleaseUnicodeHost final
{
    ~ReleaseUnicodeHost() noexcept
    {
        unicode::ReleaseHost();
    }
};

struct CloseBidi final
{
    void operator()(UBiDi* bidi) const noexcept
    {
        ubidi_close(bidi);
    }
};

struct CloseBreakIterator final
{
    void operator()(UBreakIterator* iterator) const noexcept
    {
        ubrk_close(iterator);
    }
};

struct LineBreak final
{
    int32 Limit{};   // First UTF-16 unit of the next line.
    int32 TextEnd{}; // Excludes a mandatory line separator (including CRLF).
};

struct ScriptSpan final
{
    int32 Begin{};
    int32 End{};
    UScriptCode Script = USCRIPT_COMMON;
};

struct LineDraft final
{
    explicit LineDraft(FontSystem& inoutSystem) noexcept : System(inoutSystem) {}

    ~LineDraft() noexcept
    {
        DestroyRuns(System, {Runs.GetData(), Runs.GetSize()});
    }

    FontSystem& System;
    Array<ParagraphRun> Runs;
    float32 Advance{};
    float32 Ascent{};
    float32 Descent{};
    float32 LineAdvance{};
};

[[nodiscard]] Status MeasureRun(FontSystem& inoutSystem, LayoutId layout, LayoutMetrics& outMetrics) noexcept
{
    LayoutView view;
    const Status status = GetLayout(&inoutSystem, layout, &view);
    outMetrics = view.Metrics;
    return status;
}

[[nodiscard]] Status ShapeWithFontPolicy(FontSystem& inoutSystem,
                                         std::string_view line,
                                         uint32 begin,
                                         uint32 end,
                                         const RunSpec& runSpec,
                                         const ParagraphFontPolicy& policy,
                                         LayoutId& outLayout,
                                         LayoutMetrics& outMetrics) noexcept
{
    // A face must shape the entire bidi/script item. Keeping the item intact also keeps
    // cursive joining, Indic syllables and combining sequences intact during fallback.
    for (const FontId font : policy.Fonts)
    {
        LayoutId candidate;
        const Status status = internal::ShapeRange(inoutSystem, font, line, begin, end, runSpec, candidate);
        if (status != Status::Ok)
        {
            return status;
        }
        LUDUS_CHECK(MeasureRun(inoutSystem, candidate, outMetrics) == Status::Ok);
        if (outMetrics.MissingGlyphCount == 0)
        {
            outLayout = candidate;
            return Status::Ok;
        }
        LUDUS_CHECK(DestroyLayout(&inoutSystem, candidate) == Status::Ok);
    }

    if (policy.MissingGlyphs == MissingGlyphPolicy::Reject)
    {
        return Status::UnsupportedFont;
    }
    const Status status = internal::ShapeRange(inoutSystem, policy.Fonts[0], line, begin, end, runSpec, outLayout);
    if (status == Status::Ok)
    {
        LUDUS_CHECK(MeasureRun(inoutSystem, outLayout, outMetrics) == Status::Ok);
    }
    return status;
}

[[nodiscard]] Status AppendRun(LineDraft& inoutLine,
                               std::string_view source,
                               uint32 lineStart,
                               uint32 itemStart,
                               uint32 itemEnd,
                               const RunSpec& runSpec,
                               const ParagraphFontPolicy& policy) noexcept
{
    LayoutId layout;
    LayoutMetrics metrics;
    const Status status = ShapeWithFontPolicy(inoutLine.System,
                                              source,
                                              itemStart - lineStart,
                                              itemEnd - lineStart,
                                              runSpec,
                                              policy,
                                              layout,
                                              metrics);
    if (status != Status::Ok)
    {
        return status;
    }
    if (inoutLine.Runs.TryAdd({layout, itemStart, inoutLine.Advance}) == false)
    {
        LUDUS_CHECK(DestroyLayout(&inoutLine.System, layout) == Status::Ok);
        return Status::OutOfMemory;
    }
    inoutLine.Advance += metrics.AdvanceX;
    inoutLine.Ascent = foundation::math::Max(inoutLine.Ascent, metrics.Ascent);
    inoutLine.Descent = foundation::math::Max(inoutLine.Descent, metrics.Descent);
    inoutLine.LineAdvance = foundation::math::Max(inoutLine.LineAdvance, metrics.LineAdvance);
    return Status::Ok;
}

// Thanks to the Unicode Consortium, UAX #29 (https://unicode.org/reports/tr29/).
// ICU supplies extended grapheme boundaries so itemization never splits a cluster for script choice.
[[nodiscard]] bool CollectScriptSpans(const icu::UnicodeString& text,
                                      UBreakIterator* graphemes,
                                      int32 begin,
                                      int32 end,
                                      Array<ScriptSpan>& outSpans) noexcept
{
    outSpans.Clear();
    int32 spanStart = begin;
    UScriptCode script = USCRIPT_COMMON;
    for (int32 clusterStart = begin; clusterStart < end;)
    {
        const int32 clusterEnd = foundation::math::Min(ubrk_following(graphemes, clusterStart), end);
        for (int32 offset = clusterStart; offset < clusterEnd;)
        {
            const UChar32 codePoint = text.char32At(offset);
            offset += U16_LENGTH(codePoint);
            UErrorCode error = U_ZERO_ERROR;
            const UScriptCode next = uscript_getScript(codePoint, &error);
            if (U_FAILURE(error) != 0 || next == USCRIPT_COMMON || next == USCRIPT_INHERITED || next == USCRIPT_UNKNOWN)
            {
                continue;
            }
            if (script != USCRIPT_COMMON && script != next)
            {
                if (outSpans.TryAdd({spanStart, clusterStart, script}) == false)
                {
                    return false;
                }
                spanStart = clusterStart;
            }
            script = next;
            break;
        }
        clusterStart = clusterEnd;
    }
    return outSpans.TryAdd({spanStart, end, script});
}

struct ParagraphInput final
{
    const ParagraphSpec& Spec;
    std::string_view Utf8;
    const icu::UnicodeString& Utf16;
    BorrowedView<const uint32> BytesAtUnit;
    const UBiDi* Bidi;
    UBiDi* LineBidi;
    UBreakIterator* Graphemes;
};

[[nodiscard]] Status AppendVisualRun(const ParagraphInput& input,
                                     int32 lineBegin,
                                     int32 lineEnd,
                                     int32 runBegin,
                                     int32 runEnd,
                                     Direction direction,
                                     Array<ScriptSpan>& inoutSpans,
                                     LineDraft& inoutLine) noexcept
{
    if (CollectScriptSpans(input.Utf16, input.Graphemes, runBegin, runEnd, inoutSpans) == false)
    {
        return Status::OutOfMemory;
    }

    const uint32 lineStart = input.BytesAtUnit[static_cast<usize>(lineBegin)];
    const uint32 lineLimit = input.BytesAtUnit[static_cast<usize>(lineEnd)];
    const std::string_view source = input.Utf8.substr(lineStart, lineLimit - lineStart);
    for (usize index = 0; index < inoutSpans.GetSize(); ++index)
    {
        const ScriptSpan& span =
            inoutSpans[direction == Direction::LeftToRight ? index : inoutSpans.GetSize() - 1 - index];
        const char* script = uscript_getShortName(span.Script);
        RunSpec spec;
        spec.PixelHeight = input.Spec.PixelHeight;
        spec.LanguageTag = input.Spec.Language;
        spec.TextDirection = direction;
        for (usize byte = 0; byte < sizeof(spec.Script); ++byte)
        {
            spec.Script[byte] = script[byte];
        }
        const Status status = AppendRun(inoutLine,
                                        source,
                                        lineStart,
                                        input.BytesAtUnit[static_cast<usize>(span.Begin)],
                                        input.BytesAtUnit[static_cast<usize>(span.End)],
                                        spec,
                                        input.Spec.FontPolicy);
        if (status != Status::Ok)
        {
            return status;
        }
    }
    return Status::Ok;
}

// Thanks to the Unicode Consortium, UAX #9 (https://unicode.org/reports/tr9/), §3.4.
// ICU resolves L1/L2 for the actual line, including resetting trailing whitespace levels.
[[nodiscard]] Status ShapeLine(const ParagraphInput& input, int32 begin, int32 end, LineDraft& inoutLine) noexcept
{
    if (begin == end)
    {
        RunSpec spec;
        spec.PixelHeight = input.Spec.PixelHeight;
        spec.LanguageTag = input.Spec.Language;
        LayoutId layout;
        const Status status =
            internal::ShapeRange(inoutLine.System, input.Spec.FontPolicy.Fonts[0], {}, 0, 0, spec, layout);
        if (status != Status::Ok)
        {
            return status;
        }
        LayoutMetrics metrics;
        LUDUS_CHECK(MeasureRun(inoutLine.System, layout, metrics) == Status::Ok);
        LUDUS_CHECK(DestroyLayout(&inoutLine.System, layout) == Status::Ok);
        inoutLine.Ascent = metrics.Ascent;
        inoutLine.Descent = metrics.Descent;
        inoutLine.LineAdvance = metrics.LineAdvance;
        return Status::Ok;
    }

    UErrorCode error = U_ZERO_ERROR;
    ubidi_setLine(input.Bidi, begin, end, input.LineBidi, &error);
    if (U_FAILURE(error) != 0)
    {
        return Status::BackendFailure;
    }
    const int32 count = ubidi_countRuns(input.LineBidi, &error);
    if (U_FAILURE(error) != 0)
    {
        return Status::BackendFailure;
    }

    Array<ScriptSpan> spans;
    for (int32 index = 0; index < count; ++index)
    {
        int32 runBegin = 0;
        int32 runLength = 0;
        const UBiDiDirection bidiDirection = ubidi_getVisualRun(input.LineBidi, index, &runBegin, &runLength);
        const Direction direction = bidiDirection == UBIDI_RTL ? Direction::RightToLeft : Direction::LeftToRight;
        const Status status = AppendVisualRun(input,
                                              begin,
                                              end,
                                              begin + runBegin,
                                              begin + runBegin + runLength,
                                              direction,
                                              spans,
                                              inoutLine);
        if (status != Status::Ok)
        {
            return status;
        }
    }
    return Status::Ok;
}

[[nodiscard]] Status PublishLine(const ParagraphInput& input,
                                 int32 begin,
                                 int32 end,
                                 LineDraft& inoutLine,
                                 float32& inoutTop,
                                 ParagraphLayout& inoutParagraph) noexcept
{
    const float32 height = foundation::math::Max(inoutLine.LineAdvance, inoutLine.Ascent + inoutLine.Descent);
    const ParagraphLine line
    {
        .SourceBegin = input.BytesAtUnit[static_cast<usize>(begin)],
        .SourceEnd = input.BytesAtUnit[static_cast<usize>(end)],
        .FirstRun = inoutParagraph.Runs.GetSize(),
        .RunCount = inoutLine.Runs.GetSize(),
        .AdvanceX = inoutLine.Advance,
        .BaselineY = inoutTop + inoutLine.Ascent,
        .Height = height,
    };
    if (inoutParagraph.Lines.TryAdd(line) == false ||
        inoutParagraph.Runs.TryAddRange({inoutLine.Runs.GetData(), inoutLine.Runs.GetSize()}) == false)
    {
        return Status::OutOfMemory;
    }
    inoutLine.Runs.Clear(); // Ownership transferred to the paragraph.
    inoutTop += height;
    return Status::Ok;
}

[[nodiscard]] Status AppendWrappedLines(const ParagraphInput& input,
                                        BorrowedView<const LineBreak> breaks,
                                        int32& inoutBegin,
                                        float32& inoutTop,
                                        ParagraphLayout& inoutParagraph) noexcept
{
    for (usize first = 0; first < breaks.GetSize();)
    {
        usize last = breaks.GetSize() - 1;
        if (input.Spec.WrapWidth != 0)
        {
            // Probe increasingly long prefixes to bound work for wide lines. The
            // first legal break is always usable, even if that item overflows.
            usize fitting = first;
            usize step = 1;
            while (fitting < last)
            {
                const usize probe = fitting + foundation::math::Min(step, last - fitting);
                LineDraft measured(inoutParagraph.System);
                const Status status = ShapeLine(input, inoutBegin, breaks[probe].TextEnd, measured);
                // A longer probe can exceed the shaping budget or require a
                // face that covers both sides of a legal break. Try shorter
                // lines before rejecting the first available break.
                const bool canTryShorter = status == Status::ResourceLimit || status == Status::UnsupportedFont;
                if (status != Status::Ok && canTryShorter == false)
                {
                    return status;
                }
                if (canTryShorter == true || measured.Advance > input.Spec.WrapWidth)
                {
                    last = probe - 1;
                    step = 1;
                }
                else
                {
                    fitting = probe;
                    step = foundation::math::Min(step + step, last - fitting);
                }
            }
        }
        LineDraft line(inoutParagraph.System);
        const Status shaped = ShapeLine(input, inoutBegin, breaks[last].TextEnd, line);
        if (shaped != Status::Ok)
        {
            return shaped;
        }
        const Status published = PublishLine(input, inoutBegin, breaks[last].TextEnd, line, inoutTop, inoutParagraph);
        if (published != Status::Ok)
        {
            return published;
        }
        inoutBegin = breaks[last].Limit;
        first = last + 1;
    }
    return Status::Ok;
}

[[nodiscard]] bool IsMandatorySeparator(UChar32 codePoint) noexcept
{
    const int32 lineBreak = u_getIntPropertyValue(codePoint, UCHAR_LINE_BREAK);
    return lineBreak == U_LB_MANDATORY_BREAK || lineBreak == U_LB_CARRIAGE_RETURN || lineBreak == U_LB_LINE_FEED ||
           lineBreak == U_LB_NEXT_LINE;
}

// Thanks to the Unicode Consortium, UAX #14 (https://unicode.org/reports/tr14/),
// and the ICU contributors, "Boundary Analysis" and the dictionary line-break rules:
// https://unicode-org.github.io/icu/userguide/boundaryanalysis/ .
[[nodiscard]] Status
BuildLines(const ParagraphInput& input, UBreakIterator* lineBreaks, ParagraphLayout& inoutParagraph) noexcept
{
    Array<LineBreak> breaks;
    int32 begin = 0;
    float32 top = 0;
    const int32 length = input.Utf16.length();
    bool hasTrailingSeparator = length == 0;
    for (int32 limit = ubrk_next(lineBreaks); limit != UBRK_DONE; limit = ubrk_next(lineBreaks))
    {
        const bool isMandatory = ubrk_getRuleStatus(lineBreaks) >= UBRK_LINE_HARD;
        if (isMandatory == false && limit != length && ubrk_isBoundary(input.Graphemes, limit) == 0)
        {
            continue;
        }

        int32 end = limit;
        if (isMandatory == true)
        {
            while (end > begin && IsMandatorySeparator(input.Utf16.char32At(end - 1)) == true)
            {
                --end;
            }
        }
        if (breaks.TryAdd({limit, end}) == false)
        {
            return Status::OutOfMemory;
        }
        if (isMandatory == true || limit == length)
        {
            const Status status =
                AppendWrappedLines(input, {breaks.GetData(), breaks.GetSize()}, begin, top, inoutParagraph);
            if (status != Status::Ok)
            {
                return status;
            }
            breaks.Clear();
            hasTrailingSeparator = end < limit;
        }
    }
    if (hasTrailingSeparator == true)
    {
        const LineBreak trailing{length, length};
        return AppendWrappedLines(input, {&trailing, 1}, begin, top, inoutParagraph);
    }
    return Status::Ok;
}

[[nodiscard]] Status MapByteOffsets(std::string_view utf8, Array<uint32>& outOffsets) noexcept
{
    if (outOffsets.TryEnsureCapacity(utf8.size() + 1) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize offset = 0; offset < utf8.size();)
    {
        uint32 codePoint = 0;
        const usize count = internal::DecodeUtf8(utf8, offset, &codePoint);
        if (count == 0)
        {
            return Status::InvalidUtf8;
        }
        constexpr uint32 FIRST_PRINTABLE_ASCII = 0x20;
        if (codePoint < FIRST_PRINTABLE_ASCII && IsMandatorySeparator(static_cast<UChar32>(codePoint)) == false)
        {
            return Status::UnsupportedText;
        }
        outOffsets.Add(static_cast<uint32>(offset));
        if (U16_LENGTH(codePoint) == 2)
        {
            outOffsets.Add(static_cast<uint32>(offset));
        }
        offset += count;
    }
    outOffsets.Add(static_cast<uint32>(utf8.size()));
    return Status::Ok;
}
} // namespace

void ParagraphDeleter::operator()(ParagraphLayout* paragraph) const noexcept
{
    delete paragraph;
}

Status ShapeParagraph(FontSystem& inoutSystem,
                      std::string_view utf8,
                      const ParagraphSpec& spec,
                      Paragraph& inoutParagraph) noexcept
{
    if (spec.FontPolicy.Fonts.IsValid() == false || spec.FontPolicy.Fonts.IsEmpty() == true ||
        internal::IsLanguageTag(spec.Language) == false || foundation::math::IsFinite(spec.WrapWidth) == false ||
        spec.WrapWidth < 0 || spec.BaseDirection > ParagraphDirection::RightToLeft ||
        spec.FontPolicy.MissingGlyphs > MissingGlyphPolicy::UseNotdef)
    {
        return Status::InvalidArgument;
    }
    if (utf8.size() > internal::GetMaximumTextBytes(inoutSystem))
    {
        return Status::ResourceLimit;
    }
    for (const FontId font : spec.FontPolicy.Fonts)
    {
        uint32 glyphCount = 0;
        const Status status = GetGlyphCount(&inoutSystem, font, &glyphCount);
        if (status != Status::Ok)
        {
            return status;
        }
    }

    if (unicode::TryRetainHost() == false)
    {
        return Status::NotReady;
    }
    const ReleaseUnicodeHost host;
    icu::Locale locale("und");
    if (U_FAILURE(unicode::MakeLocale(spec.Language, locale)) != 0)
    {
        return Status::InvalidArgument;
    }

    Array<uint32> offsets;
    const Status mapped = MapByteOffsets(utf8, offsets);
    if (mapped != Status::Ok)
    {
        return mapped;
    }
    const icu::UnicodeString text = unicode::MakeUnicodeString(utf8);

    UBiDi* paragraphBidiOrNull = ubidi_open();
    UBiDi* lineBidiOrNull = ubidi_open();
    const UniquePtr<UBiDi, CloseBidi> paragraphBidi(paragraphBidiOrNull);
    const UniquePtr<UBiDi, CloseBidi> lineBidi(lineBidiOrNull);
    if (paragraphBidi.Get() == nullptr || lineBidi.Get() == nullptr)
    {
        return Status::BackendFailure;
    }
    UBiDiLevel level = UBIDI_DEFAULT_LTR;
    if (spec.BaseDirection != ParagraphDirection::FirstStrongLeftToRight)
    {
        level = spec.BaseDirection == ParagraphDirection::LeftToRight ? UBIDI_LTR : UBIDI_RTL;
    }
    UErrorCode error = U_ZERO_ERROR;
    ubidi_setPara(paragraphBidi.Get(), text.getBuffer(), text.length(), level, nullptr, &error);
    UBreakIterator* graphemesOrNull =
        ubrk_open(UBRK_CHARACTER, locale.getName(), text.getBuffer(), text.length(), &error);
    const UniquePtr<UBreakIterator, CloseBreakIterator> graphemes(graphemesOrNull);
    UBreakIterator* linesOrNull = ubrk_open(UBRK_LINE, locale.getName(), text.getBuffer(), text.length(), &error);
    const UniquePtr<UBreakIterator, CloseBreakIterator> lines(linesOrNull);
    if (U_FAILURE(error) != 0)
    {
        return Status::BackendFailure;
    }

    ParagraphLayout* candidateOrNull = new (std::nothrow) ParagraphLayout(inoutSystem);
    Paragraph candidate(candidateOrNull);
    if (candidate.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }

    const ParagraphInput input
    {
        .Spec = spec,
        .Utf8 = utf8,
        .Utf16 = text,
        .BytesAtUnit = {offsets.GetData(), offsets.GetSize()},
        .Bidi = paragraphBidi.Get(),
        .LineBidi = lineBidi.Get(),
        .Graphemes = graphemes.Get(),
    };
    const Status status = BuildLines(input, lines.Get(), *candidate);
    if (status == Status::Ok)
    {
        inoutParagraph = foundation::Move(candidate);
    }
    return status;
}

BorrowedView<const ParagraphLine> GetParagraphLines(const ParagraphLayout& paragraph) noexcept
{
    return {paragraph.Lines.GetData(), paragraph.Lines.GetSize()};
}

BorrowedView<const ParagraphRun> GetParagraphRuns(const ParagraphLayout& paragraph) noexcept
{
    return {paragraph.Runs.GetData(), paragraph.Runs.GetSize()};
}
} // namespace ludus::text
