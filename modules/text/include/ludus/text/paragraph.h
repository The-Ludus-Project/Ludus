#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/text/font_system.h>

namespace ludus::text
{
/// How the Unicode bidi algorithm chooses the base level of each paragraph.
enum class ParagraphDirection : foundation::uint8
{
    FirstStrongLeftToRight, ///< Detect the first strong character, defaulting to left-to-right.
    LeftToRight,            ///< Force a left-to-right base level.
    RightToLeft,            ///< Force a right-to-left base level.
};

/// Behavior when no face in the supplied stack shapes the complete item.
enum class MissingGlyphPolicy : foundation::uint8
{
    Reject,    ///< Return UnsupportedFont and leave the previous paragraph intact.
    UseNotdef, ///< Keep the first face's shaped result, including missing glyphs.
};

/// Caller-selected font stack for the text's provider locale. System fonts are never consulted.
struct ParagraphFontPolicy final
{
    foundation::BorrowedView<const FontId>
        Fonts; ///< Ordered, live faces from the supplied FontSystem; borrowed for the call.
    MissingGlyphPolicy MissingGlyphs = MissingGlyphPolicy::Reject; ///< Treatment of an uncovered item.
};

/// Inputs for horizontal paragraph shaping and wrapping in physical pixels.
struct ParagraphSpec final
{
    uint32 PixelHeight = RunSpec{}.PixelHeight; ///< Integer physical EM pixel height, with the same range as ShapeRun.
    std::string_view Language = "und";          ///< Counted BCP 47 provider locale, borrowed for the call.
    ParagraphDirection BaseDirection = ParagraphDirection::FirstStrongLeftToRight; ///< Bidi base direction.
    float32 WrapWidth = 0;          ///< Positive finite physical pixels; zero disables soft wrapping.
    ParagraphFontPolicy FontPolicy; ///< Font choice and missing-glyph treatment.
};

/// One positioned, visual-order run of a paragraph.
struct ParagraphRun final
{
    LayoutId Layout;      ///< Borrowed shaped run; use GetLayout and do not pass this handle to DestroyLayout.
    uint32 SourceBegin{}; ///< Original UTF-8 byte offset; add a glyph's run-local Cluster to this value.
    float32 OffsetX{};    ///< Horizontal run origin from the line's left edge, in physical pixels.
};

/// One line in top-to-bottom order; runs in its range draw from left to right.
struct ParagraphLine final
{
    uint32 SourceBegin{}; ///< Original UTF-8 byte offset of the first character.
    uint32 SourceEnd{};   ///< Exclusive original UTF-8 byte offset, excluding any mandatory line separator.
    usize FirstRun{};     ///< Index in GetParagraphRuns.
    usize RunCount{};     ///< Number of visual runs in the line.
    float32 AdvanceX{};   ///< Measured physical width, which can exceed WrapWidth for an unbreakable span.
    float32 BaselineY{};  ///< Physical pixels below the top of the paragraph.
    float32 Height{};     ///< Physical line advance, including the participating faces' ascent and descent.
};

/// Immutable paragraph and run owner, used only on its FontSystem's owning thread.
struct ParagraphLayout;

/// Releases the paragraph and all its retained layouts.
struct ParagraphDeleter final
{
    /// Releases a complete paragraph and unpins its FontSystem on the owning thread.
    void operator()(ParagraphLayout* paragraph) const noexcept;
};

/// Move-only owner of a shaped paragraph. Its FontSystem must outlive it.
using Paragraph = foundation::core::UniquePtr<ParagraphLayout, ParagraphDeleter>;

/// @brief Shapes logical UTF-8 with bidi, script itemization, wrapping and explicit font fallback.
/// @param inoutSystem FontSystem owning the selected faces and all resulting run layouts.
/// @param utf8 Borrowed logical text. Empty input produces one empty line. NUL, tab and non-line C0 controls are
/// unsupported.
/// @param spec Shaping settings. Pass the actual provider locale for localized text.
/// @param inoutParagraph Replaced only on success. Existing paragraphs and borrowed views survive failures.
/// @return Ok, or an explicit Text error. NotReady means the Unicode host must be initialized.
/// @note Available in SDKs built with Ludus::Unicode. The host is used only during the call.
[[nodiscard]] Status ShapeParagraph(FontSystem& inoutSystem,
                                    std::string_view utf8,
                                    const ParagraphSpec& spec,
                                    Paragraph& inoutParagraph) noexcept;

/// Borrows immutable line records until the paragraph is destroyed or replaced.
[[nodiscard]] foundation::BorrowedView<const ParagraphLine>
GetParagraphLines(const ParagraphLayout& paragraph) noexcept;

/// Borrows immutable visual run records until the paragraph is destroyed or replaced.
[[nodiscard]] foundation::BorrowedView<const ParagraphRun> GetParagraphRuns(const ParagraphLayout& paragraph) noexcept;
} // namespace ludus::text
