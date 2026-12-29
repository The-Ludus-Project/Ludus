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

enum class ShaderDialect : foundation::uint8;

/// Which syntax boundaries to compare or trigger when formatting automatically.
enum class AutomaticFormatScope : foundation::uint8
{
    Typed,        ///< The semicolon or closing block brace just entered.
    Regions,      ///< Changed statements and their adjacent alignment groups.
    Declarations, ///< Changed top-level units, including attached documentation.
};

/// Resolve automatic targets for FormatSelections or FormatSlangSelections without changing either input.
/// Inputs borrow UTF-8 under the same limits as FormatSource. Typed uses the byte offset of the typed
/// character and ignores saved. Other scopes compare against the last accepted text, empty for new files.
/// Ready replaces outTargets with complete ranges (possibly empty for a suppressed trigger or deletion).
/// Ambiguous units, excessive diff distance or invalid sources fail without widening the scope.
[[nodiscard]] Status FindAutomaticFormatTargets(foundation::BorrowedView<const char> text,
                                                foundation::BorrowedView<const char> saved,
                                                ShaderDialect dialect,
                                                AutomaticFormatScope scope,
                                                foundation::usize typedOffset,
                                                foundation::Array<FormatSpan>& outTargets) noexcept;

/// Replace whitespace or verified standalone prose with bytes borrowed from FormatResult::Text.
/// An edit covers only the bytes that differ and never splits a CRLF pair.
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
/// Line breaks keep their LF or CRLF; an added one follows the first line break of the source.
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

/// Why FormatSelections left a source unchanged.
enum class FormatRefusalReason : foundation::uint8
{
    /// Nothing was refused.
    None,
    /// No selection touches code, or every caret is between statements.
    NoTarget,
    /// A selection covers part of a statement or part of a bracket pair.
    CrossesUnit,
    /// The first line's indentation has to change with the lines below it but is not selected.
    IndentationOutside,
    /// The selected code lacks a bracket or terminator.
    IncompleteUnit,
};

/// @brief What FormatSelections refused, and the selections that would work instead.
struct FormatRefusal final
{
    /// Why nothing was formatted.
    FormatRefusalReason Reason = FormatRefusalReason::None;
    /// Index of the refused selection.
    foundation::usize SelectionIndex = 0;
    /// The whole statements to select instead, with the indentation that has to change. For
    /// IncompleteUnit, the unfinished code. Empty for NoTarget.
    FormatSpan Statement;
    /// The declaration around `Statement`, or empty when there is no larger complete one.
    FormatSpan Declaration;
};

/// @brief Explain a refusal and how to repair it, as one English sentence or two for the user.
/// @param reason Reason to explain; None gives empty text.
/// @return Text with static lifetime.
[[nodiscard]] std::string_view DescribeFormatRefusal(FormatRefusalReason reason) noexcept;

/// @brief Format complete statements of one LUSL source, chosen by selections and carets.
///
/// The whole source is laid out as FormatSource does, and only the whitespace of the chosen code
/// changes. An empty selection is a caret: it chooses the innermost complete statement, declaration,
/// enumerator, label, comment line or directive there, and may also move that code to its own line. On a header
/// or brace it chooses the whole construct. A nonempty selection must cover complete units; no edit leaves its
/// bounds. Overlapping choices are merged, and a caret between statements is ignored when another
/// selection chooses code. Either every selection is formatted or none is.
///
/// Formatting the same code again changes nothing. Deterministic and reentrant.
/// @param text UTF-8 source under the limits of FormatSource.
/// @param style Resolved LUSL style.
/// @param selections One or more half-open byte ranges of `text`, in any order, on UTF-8 boundaries.
/// @param outRefusal Receives the reason and repair when a selection is refused; otherwise reset.
/// @param outResult Receives the whole source with the chosen code formatted, and its edits.
/// @return The same value as `outResult.Outcome`: Failed with a reason in `outRefusal` for a refused
/// selection, Failed with diagnostics where FormatSource would fail, and InvalidRequest for an unusable
/// style, no selection or a selection outside the source.
[[nodiscard]] Status FormatSelections(foundation::BorrowedView<const char> text,
                                      const FormatStyle& style,
                                      foundation::BorrowedView<const FormatSpan> selections,
                                      FormatRefusal& outRefusal,
                                      FormatResult& outResult) noexcept;

/// @brief Format complete statements of one Slang source, taking their layout from another formatter.
///
/// clang-format, through `ludus_tools/slang_format.py`, lays out Slang; it cannot tell which code a selection
/// may change. This applies the selection rules of FormatSelections to its result: only whitespace of the
/// chosen code changes, comments keep their spelling, and either every selection is formatted or none is.
/// `Outer<Inner<T> >` keeps its space. Deterministic and reentrant.
/// @param text UTF-8 Slang source under the limits of FormatSource.
/// @param layout The whole of `text` as the other formatter laid it out, without reflowed comments.
/// @param selections One or more half-open byte ranges of `text`, in any order, on UTF-8 boundaries.
/// @param outRefusal Receives the reason and repair when a selection is refused; otherwise reset.
/// @param outResult Receives the whole source with the chosen code formatted, and its edits.
/// @return The same value as `outResult.Outcome`: Failed with a reason in `outRefusal` for a refused
/// selection, Failed with diagnostics when either text does not lex or `layout` holds other tokens than
/// `text`, and InvalidRequest for no selection or a selection outside the source.
[[nodiscard]] Status FormatSlangSelections(foundation::BorrowedView<const char> text,
                                           foundation::BorrowedView<const char> layout,
                                           foundation::BorrowedView<const FormatSpan> selections,
                                           FormatRefusal& outRefusal,
                                           FormatResult& outResult) noexcept;
} // namespace ludus::tooling::shader_language
