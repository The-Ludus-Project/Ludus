#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>
#include <ludus/tooling/shader_language/token.hpp>

#include "call_layout.hpp"

#include <string_view>

namespace ludus::tooling::shader_language::internal
{
/// A source beside its canonical form. Both have the same tokens, so gap `i`, the whitespace before
/// token `i`, exists in each; the last gap follows the last token.
struct PrintedSource final
{
    std::string_view Original;
    const foundation::Array<Token>& OriginalTokens;
    std::string_view Printed;
    const foundation::Array<Token>& PrintedTokens;
    /// Layout of each token.
    const foundation::Array<LayoutCell>& Cells;
};

/// One changed part of a gap.
struct GapEdit final
{
    /// Bytes of the original source to replace.
    FormatSpan Original;
    /// Bytes of the printed source that replace them.
    FormatSpan Printed;
};

/// @brief Reduce a replacement to the bytes that differ, without splitting a CRLF pair.
///
/// Drops the common start first, so added indentation is inserted right before its token.
[[nodiscard]] GapEdit
TrimGapEdit(std::string_view original, std::string_view printed, const GapEdit& replacement) noexcept;

/// @brief Publish the part of a printed source that the selections ask for.
///
/// Fills `Text` and `Edits` of `inoutResult` under the FormatSelections contract; the caller sets
/// the outcome. The result still has to be lexed again to verify it.
/// @param source Source and its canonical form.
/// @param selections Checked half-open ranges of the original source.
/// @param outRefusal Receives why nothing was formatted, or a reason of None.
/// @param inoutResult Receives the text and edits.
/// @return False when out of memory.
[[nodiscard]] bool PublishSelections(const PrintedSource& source,
                                     foundation::BorrowedView<const FormatSpan> selections,
                                     FormatRefusal& outRefusal,
                                     FormatResult& inoutResult) noexcept;
} // namespace ludus::tooling::shader_language::internal
