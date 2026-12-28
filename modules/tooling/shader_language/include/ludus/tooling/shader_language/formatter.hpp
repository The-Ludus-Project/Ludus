#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/tooling/shader_language/diagnostic.hpp>
#include <ludus/tooling/shader_language/status.hpp>

#include <string_view>

/// @file
/// The canonical LUSL source formatter; docs/modules/tooling/shader-language.md describes its rules.
namespace ludus::tooling::shader_language
{
/// Half-open byte range in the original UTF-8 input.
struct FormatSpan final
{
    foundation::usize Offset = 0; ///< First byte, or end of input for an insertion.
    foundation::usize Size = 0;   ///< Number of bytes.
};

/// Replace a whitespace gap in the original snapshot with bytes borrowed from FormatResult::Text.
struct FormatEdit final
{
    FormatSpan Original;                     ///< Range to remove from the original input.
    foundation::usize ReplacementOffset = 0; ///< First replacement byte in the result.
    foundation::usize ReplacementSize = 0;   ///< Byte count, zero for a deletion.
};

/// @brief Output of FormatSource.
struct FormatResult final
{
    /// Final outcome.
    Status Outcome = Status::InvalidRequest;
    /// The formatted source on Ready, ending in one line break unless empty; empty otherwise.
    foundation::Array<char> Text;
    /// Ordered, disjoint original-coordinate edits. Apply from last to first. Empty on failure or no change.
    foundation::Array<FormatEdit> Edits;
    /// Verbatim comment and directive body ranges in source order. Empty on failure.
    foundation::Array<FormatSpan> ProtectedSpans;
    /// Lexical problems that prevented formatting. Locations use file index zero.
    foundation::Array<Diagnostic> Diagnostics;
    /// Number of diagnostics found after `Diagnostics` reached MAX_DIAGNOSTICS.
    foundation::usize DroppedDiagnosticCount = 0;
};

/// @brief Format one LUSL source file in the Ludus style.
///
/// Works on the unpreprocessed text, so macros, conditional groups and comments are kept. Only
/// whitespace changes: lexing the result gives the same tokens and comments in the same order, and
/// formatting it again changes nothing. The style follows the repository's C++ formatting:
/// four-space indentation, braces on their own lines, indented `case` labels, single spaces around
/// binary operators, directives indented after `#` by conditional depth, and at most one blank
/// line. At 120 columns the printer packs calls, wraps signatures and expressions, aligns declaration
/// groups and lays out full scalar matrix constructors by row. Comments and directives constrain reflow.
///
/// Deterministic and reentrant.
/// @param text UTF-8 source without zero bytes, at most `shader_compiler::MAX_SOURCE_BYTES` bytes.
/// @param outResult Receives the result; any previous contents are replaced.
/// @return The same value as `outResult.Outcome`: InvalidRequest for text outside those bounds,
/// Failed when the source does not lex (an unterminated comment or string, for example) or the
/// formatted text would exceed the byte bound, nesting exceeds MAX_SYNTAX_DEPTH or verification fails.
[[nodiscard]] Status FormatSource(std::string_view text, FormatResult& outResult) noexcept;

struct FormatStyle;
/// Format a borrowed UTF-8 source with a resolved LUSL style. ColumnLimit zero retains authored breaks.
/// Otherwise layout uses the resolved column limit, alignment threshold and continuation indent.
/// The same input limits and result guarantees as FormatSource apply. An unresolved or non-LUSL
/// style returns InvalidRequest and clears the output. The caller retains both inputs until return.
[[nodiscard]] Status
FormatSource(foundation::BorrowedView<const char> text, const FormatStyle& style, FormatResult& outResult) noexcept;
} // namespace ludus::tooling::shader_language
