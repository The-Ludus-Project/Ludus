// Text analysis behind the language server's `textDocument/signatureHelp`
// (docs/modules/tooling/shader-language.md#language-server): the call whose argument list holds the
// caret, private copies of an unfinished call that the front end can check, and the `///` comment
// written above a declaration.
#pragma once

#include "support.hpp"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/tooling/shader_language/limits.hpp>

#include <string_view>

namespace ludus::tools::luslc
{
/// Parentheses, brackets and braces open before the caret that FindCallSite tracks; deeper text
/// has no call site.
inline constexpr usize MAX_OPEN_DELIMITERS = 64;
/// Named arguments FindCallSite records before the caret's argument.
inline constexpr usize MAX_CALL_LABELS = language::MAX_FUNCTION_PARAMETERS;
/// `@param` entries one Documentation keeps.
inline constexpr usize MAX_DOCUMENTED_PARAMETERS = language::MAX_FUNCTION_PARAMETERS;
/// Bytes of summary text, and separately of parameter text, one Documentation keeps; longer
/// comments are cut at this length.
inline constexpr usize MAX_DOCUMENTATION_BYTES = 4096;
/// `///` lines ReadDocumentation reads above one declaration.
inline constexpr usize MAX_DOCUMENTATION_LINES = 64;

/// What an open delimiter before the caret means for a private, closed copy of the text.
enum class DelimiterRole : uint8
{
    /// A call's or grouping parenthesis, or an index bracket: closed with `)` or `]`.
    Expression,
    /// The condition of `if`, `while` or `switch`: closed with `) {}`, which completes a statement.
    Condition,
    /// A statement block: closed with `}`, after `;` when a statement is unfinished.
    Block,
    /// A `for` header or an initializer-list brace: no simple closing text exists.
    Unclosable,
};

/// An open delimiter before the caret.
struct OpenDelimiter final
{
    /// Byte offset of the `(`, `[` or `{`.
    usize Offset = 0;
    /// The delimiter character.
    char Kind = '(';
    /// How a closed copy closes it.
    DelimiterRole Role = DelimiterRole::Expression;
};

/// @brief The call whose argument list holds the caret, as the text before the caret spells it.
///
/// Views point into the text given to FindCallSite.
struct CallSite final
{
    /// The function name written before `(`.
    std::string_view Callee;
    /// Byte offset of Callee.
    usize CalleeOffset = 0;
    /// True for a method call `value.Callee(`, whose Callee is the method's name.
    bool IsMethod = false;
    /// Byte offset of the call's `(`.
    usize OpenParenthesis = 0;
    /// Start of the caret's argument: after `(` or after the last top-level comma.
    usize ArgumentStart = 0;
    /// End of the arguments written before the caret's: the last top-level comma, or the byte after
    /// `(` when there is none.
    usize CompletedEnd = 0;
    /// Arguments written before the caret's.
    uint32 ArgumentsBefore = 0;
    /// Positional (unnamed) arguments written before the caret's.
    uint32 PositionalBefore = 0;
    /// The caret's argument's parameter name when it is named (`receiver = `); empty otherwise.
    std::string_view Label;
    /// True when the caret's argument has text, or follows a comma: the call has that argument.
    bool IsArgumentWritten = false;
    /// Parameter names of the named arguments written before the caret's.
    StaticArray<std::string_view, MAX_CALL_LABELS> Labels{};
    /// Entries of Labels in use.
    usize LabelCount = 0;
    /// Delimiters open around the call's `(`, outermost first.
    StaticArray<OpenDelimiter, MAX_OPEN_DELIMITERS> Enclosing{};
    /// Entries of Enclosing in use.
    usize EnclosingCount = 0;
};

/// @brief Find the innermost function call whose argument list holds byte `caret` of `text`.
///
/// Comments and preprocessor lines are skipped. A grouping parenthesis or an index bracket inside
/// an argument belongs to the enclosing call; a statement block ends the search. Keywords such as
/// `if` are not calls; CallSite::IsMethod marks method calls (`value.Name(`).
/// @param text The document text.
/// @param caret Byte offset of the caret; positions beyond the text mean its end.
/// @param outCall Receives the call; unspecified when the result is false.
/// @return False when no call's arguments hold the caret, the caret is in a comment, or more than
/// MAX_OPEN_DELIMITERS delimiters are open.
[[nodiscard]] bool FindCallSite(std::string_view text, usize caret, CallSite& outCall) noexcept;

/// @brief Find the `)` that closes the `(` at `openParenthesis` of `text`, skipping comments.
/// @param text The document text.
/// @param openParenthesis Byte offset of the `(`.
/// @param outEnd Receives the offset after the `)`; unchanged when the result is false.
/// @return False when the text, or a `;`, `{` or `}` outside nested delimiters, comes first: the
/// call is unfinished.
[[nodiscard]] bool FindCallEnd(std::string_view text, usize openParenthesis, usize& outEnd) noexcept;

/// The offset of the first byte of text[offset, end) that is not whitespace or inside a comment, or
/// `end`.
[[nodiscard]] usize SkipTrivia(std::string_view text, usize offset, usize end) noexcept;

/// @brief Append the text that closes every delimiter around `call`, after a copy of the document
/// that ends with the call's `)`.
/// @return False when a delimiter has no simple closing text or memory runs out.
[[nodiscard]] bool AppendCallClosers(const CallSite& call, Array<char>& inoutText) noexcept;

/// @brief Write `text` up to the call's completed arguments, then text that closes the call and
/// every delimiter around it, so an unfinished call parses as a complete document.
///
/// Byte offsets before CallSite::CompletedEnd are unchanged; the rest of the document is dropped.
/// @return False when a delimiter around the call has no simple closing text or memory runs out.
[[nodiscard]] bool MakeClosedCallText(std::string_view text, const CallSite& call, Array<char>& outText) noexcept;

/// @brief Write `text` up to the outermost block around the call, closed empty, or up to the start
/// of the declaration holding the call when no block encloses it.
///
/// The fallback when MakeClosedCallText still does not parse: the declarations before the call
/// remain, without the statements of the function being edited.
/// @return False when memory runs out.
[[nodiscard]] bool MakeEmptiedBodyText(std::string_view text, const CallSite& call, Array<char>& outText) noexcept;

/// One `@param` entry of a Documentation.
struct DocumentedParameter final
{
    /// The parameter name, pointing into the documented text.
    std::string_view Name;
    /// Start of its text in Documentation::ParameterText.
    usize First = 0;
    /// Bytes of its text.
    usize Size = 0;
};

/// @brief The `///` comment of one declaration, as signature help shows it.
///
/// Wrapped lines are joined with spaces; an empty `///` line starts a new paragraph, and other
/// `@` tags start a new line of the summary.
struct Documentation final
{
    /// Everything except `@param` entries.
    Array<char> Summary;
    /// Text of the `@param` entries, one after another.
    Array<char> ParameterText;
    /// The `@param` entries, in comment order.
    StaticArray<DocumentedParameter, MAX_DOCUMENTED_PARAMETERS> Parameters{};
    /// Entries of Parameters in use.
    usize ParameterCount = 0;

    /// True when the declaration has no `///` comment text.
    [[nodiscard]] bool IsEmpty() const noexcept;
    /// The summary text.
    [[nodiscard]] std::string_view GetSummary() const noexcept;
    /// The text of the `@param` entry for `name`, or an empty view.
    [[nodiscard]] std::string_view GetParameter(std::string_view name) const noexcept;
};

/// @brief Read the `///` lines written directly above byte `offset` of `text`.
///
/// Only whitespace may precede `offset` on its line, and the comment lines must be adjacent to it.
/// At most MAX_DOCUMENTATION_LINES lines and MAX_DOCUMENTATION_BYTES of text are kept.
/// @param text The text of the declaring file.
/// @param offset Byte offset of the declaration's first token.
/// @param outDocumentation Receives the comment; empty when there is none.
void ReadDocumentation(std::string_view text, usize offset, Documentation& outDocumentation) noexcept;

/// True when `text` holds only spaces, tabs and line breaks.
[[nodiscard]] bool IsBlank(std::string_view text) noexcept;
} // namespace ludus::tools::luslc
