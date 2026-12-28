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

/// Replace a whitespace gap or verified standalone prose group in the original snapshot with bytes borrowed from
/// FormatResult::Text.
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
    /// Verbatim control ranges and unchanged comment and directive tokens in source order. Empty on failure.
    foundation::Array<FormatSpan> ProtectedSpans;
    /// Lexical, override or layout problems that prevented formatting. Locations use file index zero.
    foundation::Array<Diagnostic> Diagnostics;
    /// Number of diagnostics found after `Diagnostics` reached MAX_DIAGNOSTICS.
    foundation::usize DroppedDiagnosticCount = 0;
};

/// @brief Format one LUSL source file in the Ludus style.
///
/// Operates before preprocessing. All code tokens and their order are preserved. Only standalone
/// line-comment prose may change comment boundaries. Reflow preserves the prefix kind and ordered
/// words, punctuation and documentation tags at the same code anchor. Other comments retain their
/// exact spelling. Standalone lusl-format off/on and skip protect bytes, and keep preserves breaks.
/// Reformatting the result leaves it unchanged. The default style uses
/// four-space indentation, braces on their own lines, indented `case` labels, single spaces around
/// binary operators, directives indented after `#` by conditional depth, and at most one blank
/// line. At 120 columns the printer packs calls, wraps signatures and expressions, aligns declaration
/// groups and lays out full scalar matrix constructors by row. Comments and directives constrain reflow.
///
/// Deterministic and reentrant.
/// @param text UTF-8 source without zero bytes, at most `shader_compiler::MAX_SOURCE_BYTES` bytes.
/// @param outResult Receives the result; any previous contents are replaced.
/// @return The same value as `outResult.Outcome`: InvalidRequest for text outside those bounds,
/// Failed when the source does not lex, an override is incomplete or unmatched, the
/// formatted text would exceed the byte bound, nesting exceeds MAX_SYNTAX_DEPTH or verification fails.
[[nodiscard]] Status FormatSource(std::string_view text, FormatResult& outResult) noexcept;

struct FormatStyle;
/// Format a borrowed UTF-8 source with a resolved LUSL style. ColumnLimit zero retains authored breaks.
/// Otherwise layout uses the resolved column limit, alignment threshold and continuation indent.
/// ColumnLimit zero or ReflowComments: Never preserves comment spellings exactly.
/// The same input limits and result guarantees as FormatSource apply. An unresolved or non-LUSL
/// style returns InvalidRequest and clears the output. The caller retains both inputs until return.
[[nodiscard]] Status
FormatSource(foundation::BorrowedView<const char> text, const FormatStyle& style, FormatResult& outResult) noexcept;
} // namespace ludus::tooling::shader_language
