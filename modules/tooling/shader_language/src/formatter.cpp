// Token-based formatter. Like clang-format it works on the unpreprocessed token stream, so it keeps
// macros and conditional groups. Only verified standalone prose can change comment boundaries.

#include <ludus/tooling/shader_language/formatter.hpp>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/strings/utf8.hpp>
#include <ludus/tooling/shader_compiler/compiler.hpp>
#include <ludus/tooling/shader_language/limits.hpp>

#include "internal/call_layout.hpp"
#include "internal/comment_layout.hpp"
#include "internal/diagnostic_sink.hpp"
#include "internal/format_controls.hpp"
#include "internal/format_selection.hpp"
#include "internal/format_style.hpp"
#include "internal/format_units.hpp"
#include "internal/keywords.hpp"
#include "internal/lexer.hpp"

namespace ludus::tooling::shader_language
{
namespace
{
using foundation::Array;
using foundation::uint32;
using foundation::usize;
using internal::ComposeMessage;

struct Indentation final
{
    const FormatStyle* StyleOrNull;
    usize Block;
    usize Directive;
    bool ShouldKeepBlankLines;
    internal::CallStyle Calls;
};
/// Most line breaks kept between two tokens: one blank line.
constexpr uint32 MAX_LINE_BREAKS = 2;

/// One open bracket while formatting.
struct OpenBracket final
{
    Punctuator Symbol = Punctuator::None;
    /// A `{` that opens a block, rather than an initializer list.
    bool IsBlock = false;
    /// A block whose `case` bodies are indented one extra level.
    bool IsSwitchBody = false;
    /// The switch body is currently inside a `case` clause.
    bool IsInCaseBody = false;
    /// The body of a `do` loop, whose `}` stays on the line of `while`.
    bool IsDoBody = false;
    /// The body of an `enum`, whose enumerators each start a line like statements.
    bool IsEnumBody = false;
    /// A `[` that starts an attribute list at a statement boundary.
    bool IsAttribute = false;
    /// Output column just after the bracket.
    usize AlignColumn = 0;
    /// Indentation of the line holding the bracket.
    usize LineIndent = 0;
    /// Something follows the bracket on its line, so continuation lines align after it.
    bool HasContentAfter = false;
};

/// The layout facts one formatting pass gives the next: the first pass finds which tokens start a
/// line, and the second one uses the paddings computed from them.
struct BindingLayout final
{
    Array<internal::LayoutCell> Cells;
    /// Per token: extra spaces before a binding operator, or empty when nothing is aligned.
    Array<usize> Paddings;
};

/// A bracket pair while looking for the argument lists to align.
struct BindingGroup final
{
    /// Column of the aligned `=`, counted from the start of a label.
    usize EqualsColumn = 0;
    /// Bindings found that start a line or directly follow the bracket.
    uint32 BindingCount = 0;
    bool CanPad = true;
    /// The pair is an argument list. A `;` inside, as in a `for` header, rules it out.
    bool IsArgumentList = false;
    /// The next code token starts an argument.
    bool IsArgumentStart = false;
};

/// A binding whose operator may be padded.
struct AlignedBinding final
{
    /// Token index of the operator.
    usize Operator = 0;
    /// Index of its BindingGroup.
    usize Group = 0;
    /// Column of the operator's `=` without padding, counted from the start of the label.
    usize EqualsColumn = 0;
};

/// What a range request adds to a whole-source request.
struct SelectionRequest final
{
    foundation::BorrowedView<const FormatSpan> Selections;
    FormatRefusal& Refusal;
};

/// True when two spellings of a comment differ only in whitespace, as after another formatter moved it.
[[nodiscard]] bool HasSameCommentText(std::string_view left, std::string_view right) noexcept
{
    constexpr std::string_view BLANKS = " \t\r\n\v\f";
    usize leftAt = left.find_first_not_of(BLANKS);
    usize rightAt = right.find_first_not_of(BLANKS);
    while (leftAt < left.size() && rightAt < right.size() && left[leftAt] == right[rightAt])
    {
        leftAt = left.find_first_not_of(BLANKS, leftAt + 1);
        rightAt = right.find_first_not_of(BLANKS, rightAt + 1);
    }
    return leftAt == std::string_view::npos && rightAt == std::string_view::npos;
}

class Formatter final
{
public:
    Formatter(std::string_view text,
              Indentation indentation,
              ShaderDialect dialect,
              BindingLayout& inoutLayout,
              FormatResult& outResult) noexcept
        : mText(text), mIndentation(indentation), mDialect(dialect), mLayout(inoutLayout), mResult(outResult),
          mHasCrLf(isCrLf(text, false)), mSink(outResult.Diagnostics, outResult.DroppedDiagnosticCount)
    {
    }

    /// Choose breaks before alignment so padding can never influence packing on the next run.
    /// @param outShouldRender Whether the printer needs to apply a plan or binding padding.
    /// @return False when out of memory.
    [[nodiscard]] bool PlanLayout(bool& outShouldRender) noexcept
    {
        outShouldRender = false;
        if (mIndentation.Calls.Limit != 0)
        {
            usize flat = 0;
            for (usize i = 0; i < mTokens.GetSize(); ++i)
            {
                internal::LayoutCell& cell = mLayout.Cells[i];
                flat += internal::AdvanceColumn(spell(i), 0, mIndentation.Calls.Tab) + (cell.HasSpace == true ? 1 : 0);
                cell.FlatEnd = flat;
            }
            internal::PlanCalls(mText, mTokens, mIndentation.Calls, mLayout.Cells);
            for (const internal::LayoutCell& cell : mLayout.Cells)
            {
                if (cell.IsPlanned == true)
                {
                    outShouldRender = true;
                    break;
                }
            }
        }
        mLayout.Paddings.Clear();
        if (collectBindings() == false || mLayout.Paddings.TryResize(mTokens.GetSize(), 0) == false)
        {
            return false;
        }
        if (mIndentation.Calls.Limit != 0)
        {
            limitPaddings();
        }
        for (const AlignedBinding& binding : mAlignedBindings)
        {
            const BindingGroup& group = mBindingGroups[binding.Group];
            if (group.IsArgumentList == true && group.BindingCount > 1 && group.CanPad == true)
            {
                const usize padding = group.EqualsColumn - binding.EqualsColumn;
                mLayout.Paddings[binding.Operator] = padding;
                outShouldRender = outShouldRender == true || padding != 0;
            }
        }
        return true;
    }

    [[nodiscard]] Status Run() noexcept
    {
        if (validate() == false)
        {
            return finish(Status::InvalidRequest);
        }
        internal::LexInput input;
        input.Text = mText;
        input.FileIndex = 0;
        input.ShouldKeepComments = true;
        input.HasSlangSpellings = mDialect == ShaderDialect::Slang;
        const internal::LexOutcome lexed = internal::LexText(input, mTokens, mSink);
        if (lexed == internal::LexOutcome::OutOfMemory || mSink.HasOutOfMemory() == true)
        {
            return finish(Status::OutOfMemory);
        }
        if (lexed != internal::LexOutcome::Complete || mSink.HasErrors() == true)
        {
            return finish(Status::Failed);
        }
        if (mLayout.Cells.TryResize(mTokens.GetSize()) == false || markGenericBrackets() == false ||
            computeEndLines() == false)
        {
            return finish(Status::OutOfMemory);
        }
        if (mLayout.Paddings.IsEmpty() == true && resolveControls() == false)
        {
            return finish(mSink.HasOutOfMemory() == true ? Status::OutOfMemory : Status::Failed);
        }
        usize index = 0;
        while (index < mTokens.GetSize() && mHasFailed == false)
        {
            if (isDirectiveStart(index) == true)
            {
                index = emitDirective(index);
                continue;
            }
            emitToken(index);
            ++index;
        }
        if (mHasFailed == true)
        {
            return finish(mSink.HasOutOfMemory() == true ? Status::OutOfMemory : Status::Failed);
        }
        if (mOutput.IsEmpty() == false && appendLineBreaks(false, mTokens.GetSize()) == false)
        {
            return finish(mSink.HasOutOfMemory() == true ? Status::OutOfMemory : Status::Failed);
        }
        return finish(Status::Ready);
    }

    [[nodiscard]] Status CollectSections(AutomaticFormatScope scope,
                                         usize typedOffset,
                                         Array<internal::FormatSection>& outSections) const noexcept
    {
        return internal::CollectFormatSections(mText, mTokens, mLayout.Cells, scope, typedOffset, outSections);
    }

    /// Choose from another formatter's `layout` of this source instead of the printed one. Run has to have
    /// classified the tokens. Comments keep their authored spelling, so every token of the result is unchanged.
    [[nodiscard]] Status PublishLayout(std::string_view layout, const SelectionRequest& request) noexcept
    {
        Array<Token> tokens;
        if (lexOutput(layout, tokens) == false)
        {
            return finish(mSink.HasOutOfMemory() == true ? Status::OutOfMemory : Status::Failed);
        }
        mOutput.Clear();
        usize gap = 0;
        usize target = 0;
        for (usize i = 0; i < mTokens.GetSize(); ++i, ++target)
        {
            if (target == tokens.GetSize())
            {
                return rejectChange(mTokens[i].Location);
            }
            const Token& token = tokens[target];
            const std::string_view spelling = layout.substr(token.SpellingOffset, token.SpellingSize);
            if (appendLayout(layout.substr(gap, token.SpellingOffset - gap)) == false)
            {
                return finish(Status::OutOfMemory);
            }
            gap = usize{token.SpellingOffset} + token.SpellingSize;
            if (isPunctuator(i, Punctuator::Greater) == true && isPunctuator(i + 1, Punctuator::Greater) == true &&
                token.Symbol == Punctuator::GreaterGreater)
            {
                // `Outer<Inner<T> >` can close up, which joins two tokens. Keep the authored gap there.
                const usize begin = mTokens[i].SpellingOffset;
                const usize end = usize{mTokens[i + 1].SpellingOffset} + mTokens[i + 1].SpellingSize;
                if (appendLayout(mText.substr(begin, end - begin)) == false)
                {
                    return finish(Status::OutOfMemory);
                }
                ++i;
                continue;
            }
            const bool isSame = token.Kind == mTokens[i].Kind &&
                                (isComment(i) == true ? HasSameCommentText(spell(i), spelling) : spell(i) == spelling);
            if (isSame == false)
            {
                return rejectChange(mTokens[i].Location);
            }
            if (appendLayout(spell(i)) == false)
            {
                return finish(Status::OutOfMemory);
            }
        }
        if (target != tokens.GetSize())
        {
            return rejectChange({});
        }
        if (appendLayout(layout.substr(gap)) == false)
        {
            return finish(Status::OutOfMemory);
        }
        const std::string_view printed(mOutput.GetData(), mOutput.GetSize());
        Array<Token> check;
        if (verifyLayout(printed, check) == false)
        {
            return finish(mSink.HasOutOfMemory() == true ? Status::OutOfMemory : Status::Failed);
        }
        return publishSelections(request, printed, check);
    }

    [[nodiscard]] Status Publish(const SelectionRequest* requestOrNull) noexcept
    {
        std::string_view printed(mOutput.GetData(), mOutput.GetSize());
        Array<Token> check;
        if (verifyLayout(printed, check) == false)
        {
            return finish(mSink.HasOutOfMemory() == true ? Status::OutOfMemory : Status::Failed);
        }
        Array<internal::ProseChange> changes;
        Array<char> revised;
        const FormatStyle* styleOrNull = mIndentation.StyleOrNull;
        const Status comments = internal::FormatComments({printed, check, styleOrNull},
                                                         mLayout.Cells,
                                                         mIndentation.Calls,
                                                         requestOrNull == nullptr,
                                                         revised,
                                                         changes);
        if (comments != Status::Ready)
        {
            if (comments == Status::Failed)
            {
                mSink.ReportError(DiagnosticCode::FormattedSourceLimit,
                                  {},
                                  {},
                                  ComposeMessage("Comment layout exceeds the source limit. Shorten the file."));
            }
            return finish(comments);
        }
        if (revised.IsEmpty() == false)
        {
            mOutput = static_cast<Array<char>&&>(revised);
            printed = {mOutput.GetData(), mOutput.GetSize()};
            check.Clear();
            if (lexOutput(printed, check) == false)
            {
                return finish(mSink.HasOutOfMemory() == true ? Status::OutOfMemory : Status::Failed);
            }
        }
        usize original = 0;
        usize replacement = 0;
        usize nextChange = 0;
        usize target = 0;
        for (usize i = 0; i <= mTokens.GetSize(); ++i)
        {
            const bool isEnd = i == mTokens.GetSize();
            if ((target == check.GetSize()) != isEnd)
            {
                return rejectChange({});
            }
            const usize before = isEnd == true ? mText.size() : mTokens[i].SpellingOffset;
            const usize after = isEnd == true ? printed.size() : check[target].SpellingOffset;
            if (requestOrNull == nullptr &&
                addEdit(printed, {original, before - original}, {replacement, after - replacement}) == false)
            {
                return finish(Status::OutOfMemory);
            }
            if (isEnd == true)
            {
                break;
            }
            const internal::LayoutCell& cell = mLayout.Cells[i];
            if (nextChange < changes.GetSize() && changes[nextChange].First == i)
            {
                const internal::ProseChange& change = changes[nextChange++];
                if (internal::HasSameWords({mText, mTokens, styleOrNull},
                                           {printed, check, styleOrNull},
                                           change,
                                           target) == false)
                {
                    return rejectChange(mTokens[i].Location);
                }
                i = change.End - 1;
                target += change.Lines - 1;
                const usize oldEnd = mTokens[i].SpellingOffset + mTokens[i].SpellingSize;
                const usize newEnd = check[target].SpellingOffset + check[target].SpellingSize;
                if (addEdit(printed, {before, oldEnd - before}, {after, newEnd - after}) == false)
                {
                    return finish(Status::OutOfMemory);
                }
            }
            else
            {
                if (check[target].Kind != mTokens[i].Kind ||
                    printed.substr(after, check[target].SpellingSize) != spell(i))
                {
                    return rejectChange(mTokens[i].Location);
                }
                if (cell.IsVerbatim == true)
                {
                    if (mText.substr(original, before - original) != printed.substr(replacement, after - replacement))
                    {
                        return rejectChange(mTokens[i].Location);
                    }
                    protect(original, before - original + mTokens[i].SpellingSize);
                }
                else if (isComment(i) == true || cell.IsDirective == true)
                {
                    protect(before, mTokens[i].SpellingSize);
                }
                if (mHasFailed == true)
                {
                    return finish(Status::OutOfMemory);
                }
            }
            original = mTokens[i].SpellingOffset + mTokens[i].SpellingSize;
            replacement = check[target].SpellingOffset + check[target].SpellingSize;
            ++target;
        }
        if (requestOrNull != nullptr)
        {
            return publishSelections(*requestOrNull, printed, check);
        }
        mResult.Text = static_cast<Array<char>&&>(mOutput);
        return finish(Status::Ready);
    }

private:
    [[nodiscard]] bool appendLayout(std::string_view text) noexcept
    {
        return mOutput.TryAddRange(foundation::BorrowedView<const char>(text.data(), text.size()));
    }

    /// Select from the verified gap layout and recheck the partial result before publishing it.
    [[nodiscard]] Status
    publishSelections(const SelectionRequest& request, std::string_view printed, const Array<Token>& check) noexcept
    {
        const internal::PrintedSource source =
        {
            .Original = mText,
            .OriginalTokens = mTokens,
            .Printed = printed,
            .PrintedTokens = check,
            .Cells = mLayout.Cells,
        };
        if (internal::PublishSelections(source, request.Selections, request.Refusal, mResult) == false)
        {
            return finish(Status::OutOfMemory);
        }
        if (request.Refusal.Reason != FormatRefusalReason::None)
        {
            return finish(Status::Failed);
        }
        if (mResult.Text.GetSize() > shader_compiler::MAX_SOURCE_BYTES)
        {
            reportSourceLimit();
            return finish(Status::Failed);
        }
        Array<Token> partial;
        if (verifyLayout({mResult.Text.GetData(), mResult.Text.GetSize()}, partial) == false)
        {
            return finish(mSink.HasOutOfMemory() == true ? Status::OutOfMemory : Status::Failed);
        }
        return finish(Status::Ready);
    }

    [[nodiscard]] bool addEdit(std::string_view printed, FormatSpan original, FormatSpan replacement) noexcept
    {
        const internal::GapEdit edit = internal::TrimGapEdit(mText, printed, {original, replacement});
        return (edit.Original.Size == 0 && edit.Printed.Size == 0) ||
               mResult.Edits.TryAdd(FormatEdit{edit.Original, edit.Printed.Offset, edit.Printed.Size}) == true;
    }

    [[nodiscard]] bool lexOutput(std::string_view printed, Array<Token>& outTokens) noexcept
    {
        internal::LexInput input;
        input.Text = printed;
        input.FileIndex = 0;
        input.ShouldKeepComments = true;
        input.HasSlangSpellings = mDialect == ShaderDialect::Slang;
        const internal::LexOutcome lexed = internal::LexText(input, outTokens, mSink);
        if (lexed == internal::LexOutcome::OutOfMemory)
        {
            mSink.ReportOutOfMemory();
        }
        return lexed == internal::LexOutcome::Complete && mSink.HasErrors() == false && mSink.HasOutOfMemory() == false;
    }

    [[nodiscard]] bool verifyLayout(std::string_view printed, Array<Token>& outTokens) noexcept
    {
        if (lexOutput(printed, outTokens) == false)
        {
            return false;
        }
        if (outTokens.GetSize() != mTokens.GetSize())
        {
            (void)rejectChange({});
            return false;
        }
        for (usize i = 0; i < outTokens.GetSize(); ++i)
        {
            const Token& token = outTokens[i];
            if (token.Kind != mTokens[i].Kind || printed.substr(token.SpellingOffset, token.SpellingSize) != spell(i))
            {
                (void)rejectChange(mTokens[i].Location);
                return false;
            }
        }
        return true;
    }

    void reportSourceLimit() noexcept
    {
        mSink.ReportError(DiagnosticCode::FormattedSourceLimit,
                          SourceLocation{},
                          SourceLocation{},
                          ComposeMessage("the formatted source would exceed ",
                                         foundation::uint64{shader_compiler::MAX_SOURCE_BYTES},
                                         " bytes"));
    }

    [[nodiscard]] Status rejectChange(const SourceLocation& location) noexcept
    {
        mSink.ReportError(
            DiagnosticCode::UnexpectedToken,
            location,
            {},
            ComposeMessage("formatting changed a token. Keep the original and separate adjacent operators."));
        return finish(Status::Failed);
    }

    [[nodiscard]] Status finish(Status outcome) noexcept
    {
        if (outcome != Status::Ready)
        {
            mResult.Text.Clear();
            mResult.Edits.Clear();
            mResult.ProtectedSpans.Clear();
        }
        mResult.Outcome = outcome;
        return outcome;
    }

    [[nodiscard]] bool validate() noexcept
    {
        foundation::Utf8View checked;
        usize errorOffset = 0;
        if (mText.size() > shader_compiler::MAX_SOURCE_BYTES || mText.find('\0') != std::string_view::npos ||
            foundation::ValidateUtf8(mText, checked, errorOffset) != foundation::StringStatus::Ok)
        {
            mSink.ReportError(DiagnosticCode::InvalidRequest,
                              SourceLocation{},
                              SourceLocation{},
                              ComposeMessage("the source must be UTF-8 without zero bytes and at most ",
                                             foundation::uint64{shader_compiler::MAX_SOURCE_BYTES},
                                             " bytes"));
            return false;
        }
        return true;
    }

    // ----- Token facts ---------------------------------------------------------------------------

    [[nodiscard]] std::string_view spell(usize index) const noexcept
    {
        const Token& token = mTokens[index];
        return mText.substr(token.SpellingOffset, token.SpellingSize);
    }

    [[nodiscard]] bool isPunctuator(usize index, Punctuator symbol) const noexcept
    {
        return index < mTokens.GetSize() && mTokens[index].Kind == TokenKind::Punctuator &&
               mTokens[index].Symbol == symbol;
    }

    [[nodiscard]] bool isComment(usize index) const noexcept
    {
        return mTokens[index].Kind == TokenKind::Comment;
    }

    [[nodiscard]] bool isLineComment(usize index) const noexcept
    {
        return isComment(index) == true && spell(index).starts_with("//") == true;
    }

    [[nodiscard]] bool computeEndLines() noexcept
    {
        if (mEndLines.TryResize(mTokens.GetSize()) == false)
        {
            return false;
        }
        for (usize i = 0; i < mTokens.GetSize(); ++i)
        {
            uint32 line = mTokens[i].Location.Line;
            for (const char value : spell(i))
            {
                line += value == '\n' ? 1 : 0;
            }
            mEndLines[i] = line;
        }
        return true;
    }

    /// Next token after `index` that is not a comment, or the token count.
    [[nodiscard]] usize getNextCode(usize index) const noexcept
    {
        usize next = index + 1;
        while (next < mTokens.GetSize() && isComment(next) == true)
        {
            ++next;
        }
        return next;
    }

    /// Mark `<` and `>` pairs that enclose type arguments rather than compare.
    [[nodiscard]] bool markGenericBrackets() noexcept
    {
        if (mIsGeneric.TryResize(mTokens.GetSize(), 0) == false)
        {
            return false;
        }
        for (usize open = 0; open < mTokens.GetSize(); ++open)
        {
            if (isPunctuator(open, Punctuator::Less) == false || open == 0 ||
                mTokens[open - 1].Kind != TokenKind::Identifier)
            {
                continue;
            }
            usize nesting = 0;
            usize index = open;
            bool isGeneric = false;
            while (index < mTokens.GetSize())
            {
                const Token& token = mTokens[index];
                if (token.Kind == TokenKind::Punctuator)
                {
                    if (token.Symbol == Punctuator::Less)
                    {
                        ++nesting;
                    }
                    else if (token.Symbol == Punctuator::Greater || token.Symbol == Punctuator::GreaterGreater)
                    {
                        const usize closed = token.Symbol == Punctuator::Greater ? 1 : 2;
                        if (closed > nesting)
                        {
                            break;
                        }
                        nesting -= closed;
                        if (nesting == 0)
                        {
                            isGeneric = true;
                            break;
                        }
                    }
                    else if (token.Symbol != Punctuator::Comma && token.Symbol != Punctuator::ColonColon)
                    {
                        break;
                    }
                }
                else if (token.Kind != TokenKind::Identifier && token.Kind != TokenKind::Number)
                {
                    break;
                }
                // Bound lookahead even for an unmatched chain of template candidates.
                if (nesting > MAX_SYNTAX_DEPTH)
                {
                    break;
                }
                ++index;
            }
            if (isGeneric == true)
            {
                mLayout.Cells[open].Close = index;
                for (usize k = open; k <= index; ++k)
                {
                    if (mTokens[k].Kind == TokenKind::Punctuator)
                    {
                        mIsGeneric[k] = 1;
                    }
                }
                // The `>` of `template <...>` ends a header; the declaration starts a new line.
                if (spell(open - 1) == "template")
                {
                    mIsGeneric[index] = TEMPLATE_HEADER_CLOSE;
                }
                else if (isPunctuator(index + 1, Punctuator::LeftParenthesis) == true)
                {
                    mLayout.Cells[index + 1].Callee = open - 1;
                }
                open = index;
            }
        }
        return true;
    }

    [[nodiscard]] bool isGeneric(usize index) const noexcept
    {
        return mIsGeneric[index] != 0;
    }

    // ----- Binding alignment ---------------------------------------------------------------------

    // Reserve padding from right to left. If a child wraps beneath its opening parenthesis,
    // padding before that parenthesis moves every aligned child line by the same amount.
    void limitPaddings() noexcept
    {
        usize remaining = mAlignedBindings.GetSize();
        usize spare = mIndentation.Calls.Limit;
        for (usize end = mLayout.Cells.GetSize(); end > 0 && remaining != 0; --end)
        {
            const usize index = end - 1;
            const internal::LayoutCell& cell = mLayout.Cells[index];
            if (cell.Spare < spare)
            {
                spare = cell.Spare;
            }
            if (mAlignedBindings[remaining - 1].Operator == index)
            {
                const AlignedBinding& binding = mAlignedBindings[--remaining];
                BindingGroup& group = mBindingGroups[binding.Group];
                const usize padding = group.EqualsColumn - binding.EqualsColumn;
                if (padding > spare)
                {
                    group.CanPad = false;
                }
                else if (group.CanPad == true)
                {
                    spare -= padding;
                }
            }
            if (cell.ShouldStartLine == true)
            {
                if (cell.AlignedTo != 0 && mLayout.Cells[cell.AlignedTo].Spare > spare)
                {
                    mLayout.Cells[cell.AlignedTo].Spare = spare;
                }
                spare = mIndentation.Calls.Limit;
            }
        }
    }

    /// Columns before the `=` of a binding operator, or false when `index` is no such operator.
    [[nodiscard]] bool isBindingOperator(usize index, usize& outLeadingBytes) const noexcept
    {
        if (isPunctuator(index, Punctuator::Equal) == true || isPunctuator(index, Punctuator::EqualGreater) == true)
        {
            outLeadingBytes = 0;
            return true;
        }
        outLeadingBytes = 1;
        return isPunctuator(index, Punctuator::LessEqualGreater);
    }

    /// True when the `(` at `index` can open the arguments of a call.
    [[nodiscard]] bool isArgumentListStart(usize index) const noexcept
    {
        if (isPunctuator(index, Punctuator::LeftParenthesis) == false || index == 0)
        {
            return false;
        }
        const Token& previous = mTokens[index - 1];
        return previous.Kind == TokenKind::Identifier ? internal::IsKeyword(spell(index - 1)) == false
                                                      : isGeneric(index - 1);
    }

    /// Find each `label operator` that starts a line, or follows the `(` of its call on one line.
    [[nodiscard]] bool collectBindings() noexcept
    {
        mBindingGroups.Clear();
        mAlignedBindings.Clear();
        Array<usize> open;
        usize index = 0;
        while (index < mTokens.GetSize())
        {
            if (isDirectiveStart(index) == true)
            {
                ++index;
                while (index < mTokens.GetSize() && mTokens[index].IsAtLineStart == false)
                {
                    ++index;
                }
                continue;
            }
            if (isComment(index) == false && collectBinding(index, open) == false)
            {
                return false;
            }
            ++index;
        }
        return true;
    }

    [[nodiscard]] bool collectBinding(usize index, Array<usize>& inoutOpen) noexcept
    {
        const Token& token = mTokens[index];
        const Punctuator symbol = token.Kind == TokenKind::Punctuator ? token.Symbol : Punctuator::None;
        if (symbol == Punctuator::LeftParenthesis || symbol == Punctuator::LeftBracket ||
            symbol == Punctuator::LeftBrace)
        {
            if (inoutOpen.IsEmpty() == false)
            {
                mBindingGroups[inoutOpen.GetLast()].IsArgumentStart = false;
            }
            BindingGroup group;
            group.IsArgumentList = isArgumentListStart(index);
            group.IsArgumentStart = group.IsArgumentList;
            return inoutOpen.TryAdd(mBindingGroups.GetSize()) == true && mBindingGroups.TryAdd(group) == true;
        }
        if (inoutOpen.IsEmpty() == true)
        {
            return true;
        }
        BindingGroup& group = mBindingGroups[inoutOpen.GetLast()];
        if (symbol == Punctuator::RightParenthesis || symbol == Punctuator::RightBracket ||
            symbol == Punctuator::RightBrace)
        {
            inoutOpen.RemoveLast();
            return true;
        }
        if (symbol == Punctuator::Semicolon)
        {
            group.IsArgumentList = false;
        }
        const bool isArgumentStart = group.IsArgumentStart;
        group.IsArgumentStart = symbol == Punctuator::Comma && isGeneric(index) == false;
        const bool isPlaced = mLayout.Cells[index].ShouldStartLine == true ||
                              isPunctuator(index - 1, Punctuator::LeftParenthesis) == true;
        usize leadingBytes = 0;
        if (group.IsArgumentList == false || isArgumentStart == false || isPlaced == false ||
            token.Kind != TokenKind::Identifier || isBindingOperator(index + 1, leadingBytes) == false ||
            mLayout.Cells[index + 1].ShouldStartLine == true)
        {
            return true;
        }
        AlignedBinding binding;
        binding.Operator = index + 1;
        binding.Group = inoutOpen.GetLast();
        binding.EqualsColumn = token.SpellingSize + 1 + leadingBytes;
        if (binding.EqualsColumn > group.EqualsColumn)
        {
            group.EqualsColumn = binding.EqualsColumn;
        }
        ++group.BindingCount;
        return mAlignedBindings.TryAdd(binding);
    }

    // ----- Output --------------------------------------------------------------------------------

    [[nodiscard]] bool append(std::string_view text) noexcept
    {
        if (text.size() > shader_compiler::MAX_SOURCE_BYTES - mOutput.GetSize())
        {
            if (mHasFailed == false)
            {
                reportSourceLimit();
            }
            mHasFailed = true;
            return false;
        }
        if (mOutput.TryAddRange(foundation::BorrowedView<const char>(text.data(), text.size())) == false)
        {
            mSink.ReportOutOfMemory();
            mHasFailed = true;
            return false;
        }
        mColumn = internal::AdvanceColumn(text, mColumn, mIndentation.Calls.Tab);
        return true;
    }

    void appendSpaces(usize count) noexcept
    {
        for (usize i = 0; i < count && mHasFailed == false; ++i)
        {
            (void)append(" ");
        }
    }

    /// True when the first line break of `text` is CRLF, or `isCrLfAssumed` when it has none.
    [[nodiscard]] static bool isCrLf(std::string_view text, bool isCrLfAssumed) noexcept
    {
        const usize lineBreak = text.find('\n');
        return lineBreak == std::string_view::npos ? isCrLfAssumed : lineBreak > 0 && text[lineBreak - 1] == '\r';
    }

    /// End the line before token `next`, adding one blank line when `isBlankLineKept`, in the style of the
    /// authored line break there. A new line break follows the first one of the source.
    [[nodiscard]] bool appendLineBreaks(bool isBlankLineKept, usize next) noexcept
    {
        const usize count = isBlankLineKept == true ? MAX_LINE_BREAKS : 1;
        const Token* previousOrNull = next > 0 ? &mTokens[next - 1] : nullptr;
        // A `//` comment keeps the carriage return of its own CRLF.
        const bool isReturnKept = mOutput.GetLast() == '\r';
        const usize begin =
            previousOrNull == nullptr ? 0 : usize{previousOrNull->SpellingOffset} + previousOrNull->SpellingSize;
        const usize end = next < mTokens.GetSize() ? mTokens[next].SpellingOffset : mText.size();
        const bool hasReturn = isReturnKept == true || isCrLf(mText.substr(begin, end - begin), mHasCrLf) == true;
        for (usize i = 0; i < count; ++i)
        {
            if (append(hasReturn == true && (i > 0 || isReturnKept == false) ? "\r\n" : "\n") == false)
            {
                return false;
            }
        }
        return true;
    }

    /// End the current output line before token `next`, adding one blank line when `isBlankLineKept`.
    void breakLine(bool isBlankLineKept, usize next) noexcept
    {
        if (mOutput.IsEmpty() == true)
        {
            return;
        }
        (void)appendLineBreaks(isBlankLineKept, next);
        mIsLineEmpty = true;
    }

    // ----- Directives ----------------------------------------------------------------------------

    [[nodiscard]] bool resolveControls() noexcept
    {
        for (usize i = 0; i < mTokens.GetSize(); ++i)
        {
            if (isDirectiveStart(i) == true)
            {
                mLayout.Cells[i].IsDirective = true;
                while (i + 1 < mTokens.GetSize() && mTokens[i + 1].IsAtLineStart == false)
                {
                    mLayout.Cells[++i].IsDirective = true;
                }
            }
        }
        if (mDialect == ShaderDialect::Slang)
        {
            // The formatter that laid the source out has already honored its own markers.
            return true;
        }
        return internal::ResolveControls({mText, mTokens, mIndentation.StyleOrNull}, mLayout.Cells, mSink);
    }

    /// A `#` that is the first code on its line starts a directive.
    [[nodiscard]] bool isDirectiveStart(usize index) const noexcept
    {
        if (isPunctuator(index, Punctuator::Hash) == false)
        {
            return false;
        }
        if (mTokens[index].IsAtLineStart == true)
        {
            return true;
        }
        // Comments may precede the '#' on its line.
        usize previous = index;
        while (previous > 0)
        {
            --previous;
            if (isComment(previous) == false || mEndLines[previous] != mTokens[index].Location.Line)
            {
                return false;
            }
            if (mTokens[previous].IsAtLineStart == true)
            {
                return true;
            }
        }
        return true;
    }

    /// Emit the directive starting at `start` verbatim after its normalized `#`; return the next token.
    [[nodiscard]] usize emitDirective(usize start) noexcept
    {
        usize end = start + 1;
        while (end < mTokens.GetSize() && mTokens[end].IsAtLineStart == false)
        {
            ++end;
        }
        const usize last = end - 1;
        const bool hasName = end > start + 1 && mTokens[start + 1].Kind == TokenKind::Identifier;
        const std::string_view name = hasName == true ? spell(start + 1) : std::string_view{};
        if (name == "endif" || name == "else" || name == "elif")
        {
            mDirectiveDepth = mDirectiveDepth > 0 ? mDirectiveDepth - 1 : 0;
        }
        mLayout.Cells[start].ShouldStartLine = true;
        if (mLayout.Cells[start].IsVerbatim == true)
        {
            appendOriginalGap(start);
        }
        else
        {
            startLine(start, 0);
        }
        (void)append("#");
        if (end > start + 1)
        {
            const usize hashEnd = mTokens[start].SpellingOffset + 1;
            const usize nameStart = mTokens[start + 1].SpellingOffset;
            const bool isRaw = mLayout.Cells[start].IsVerbatim == true || hasName == false ||
                               mTokens[start].Location.Line != mTokens[start + 1].Location.Line;
            if (isRaw == false)
            {
                appendSpaces(mDirectiveDepth * mIndentation.Directive);
            }
            const usize from = isRaw == true ? hashEnd : nameStart;
            const usize to = mTokens[last].SpellingOffset + mTokens[last].SpellingSize;
            (void)append(mText.substr(from, to - from));
        }
        if (name == "if" || name == "ifdef" || name == "ifndef" || name == "else" || name == "elif")
        {
            ++mDirectiveDepth;
        }
        mIsLineEmpty = false;
        mHasForcedBreak = true;
        mPreviousToken = last;
        return end;
    }

    // ----- Line layout ---------------------------------------------------------------------------

    /// Indentation of a statement at the current block nesting.
    [[nodiscard]] usize getStatementIndent(bool isCaseLabel) const noexcept
    {
        usize indent = 0;
        usize innermostBlock = mBrackets.GetSize();
        for (usize i = 0; i < mBrackets.GetSize(); ++i)
        {
            if (mBrackets[i].IsBlock == true)
            {
                innermostBlock = i;
            }
        }
        for (usize i = 0; i < mBrackets.GetSize(); ++i)
        {
            const OpenBracket& bracket = mBrackets[i];
            if (bracket.IsBlock == false)
            {
                continue;
            }
            indent += mIndentation.Block;
            const bool isLabelLine = isCaseLabel == true && i == innermostBlock;
            if (bracket.IsSwitchBody == true && bracket.IsInCaseBody == true && isLabelLine == false)
            {
                indent += mIndentation.Block;
            }
        }
        return indent;
    }

    /// True when the previous code token ends a statement, block, label or attribute list.
    [[nodiscard]] bool isAtStatementBoundary() const noexcept
    {
        if (mPreviousCode == NO_TOKEN_INDEX)
        {
            return true;
        }
        const Token& previous = mTokens[mPreviousCode];
        if (previous.Kind != TokenKind::Punctuator)
        {
            return false;
        }
        // The `{` of an initializer list opens members, not statements.
        const bool isBlockStart = previous.Symbol == Punctuator::LeftBrace &&
                                  (mBrackets.IsEmpty() == true || mBrackets.GetLast().IsBlock == true);
        // An enumerator after `,` starts its own line, as the first one does.
        if (previous.Symbol == Punctuator::Comma && mBrackets.IsEmpty() == false &&
            mBrackets.GetLast().IsEnumBody == true)
        {
            return true;
        }
        return previous.Symbol == Punctuator::Semicolon || isBlockStart == true ||
               previous.Symbol == Punctuator::RightBrace || mPreviousCode == mLastLabelColon ||
               mPreviousCode == mLastAttributeClose || mIsGeneric[mPreviousCode] == TEMPLATE_HEADER_CLOSE;
    }

    /// Start a new output line for token `index` at `indent` columns.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a token, then its column, as in the layout cells.
    void startLine(usize index, usize indent) noexcept
    {
        const Token& token = mTokens[index];
        const uint32 gap = mPreviousToken == NO_TOKEN_INDEX ? 0 : token.Location.Line - mEndLines[mPreviousToken];
        if (mLayout.Cells[index].ShouldKeepBreaks == true)
        {
            for (uint32 i = 0; i < gap && mHasFailed == false; ++i)
            {
                breakLine(false, index);
            }
        }
        else
        {
            const bool isBlankLineKept = mIndentation.ShouldKeepBlankLines == true && gap >= MAX_LINE_BREAKS &&
                                         mIsBlockJustOpened == false && token.Symbol != Punctuator::RightBrace;
            breakLine(isBlankLineKept, index);
        }
        appendSpaces(indent);
        mLineIndent = indent;
        mIsLineEmpty = true;
    }

    [[nodiscard]] usize getContinuationIndent() const noexcept
    {
        // Only the innermost bracket decides; a block resets to statement indentation.
        // (A loop that always exits on its first pass is unreachable code to MSVC C4702.)
        if (mBrackets.IsEmpty() == false)
        {
            const OpenBracket& bracket = mBrackets[mBrackets.GetSize() - 1];
            if (bracket.IsBlock == false)
            {
                return bracket.HasContentAfter == true ? bracket.AlignColumn
                                                       : bracket.LineIndent + mIndentation.Calls.Continuation;
            }
        }
        return getStatementIndent(false) + mIndentation.Calls.Continuation;
    }

    // ----- Tokens --------------------------------------------------------------------------------

    /// True when the `{` being emitted opens a block rather than an initializer list.
    [[nodiscard]] bool isBlockBrace() const noexcept
    {
        if (mPreviousCode == NO_TOKEN_INDEX)
        {
            return true;
        }
        const Token& previous = mTokens[mPreviousCode];
        if (previous.Kind == TokenKind::Identifier)
        {
            return spell(mPreviousCode) != "return";
        }
        if (previous.Kind != TokenKind::Punctuator)
        {
            return true;
        }
        switch (previous.Symbol)
        {
            case Punctuator::Equal:
            case Punctuator::LeftParenthesis:
            case Punctuator::LeftBracket:
            case Punctuator::Comma:
            case Punctuator::Question:
                return false;
            case Punctuator::LeftBrace:
                return mBrackets.IsEmpty() == true || mBrackets.GetLast().IsBlock == true;
            case Punctuator::Colon:
                return mPreviousCode == mLastLabelColon;
            default:
                return true;
        }
    }

    /// True when `-`, `+` or `~` at the current position is a prefix operator.
    [[nodiscard]] bool isUnaryPosition() const noexcept
    {
        if (mPreviousCode == NO_TOKEN_INDEX)
        {
            return true;
        }
        const Token& previous = mTokens[mPreviousCode];
        if (previous.Kind == TokenKind::Identifier)
        {
            return internal::IsKeyword(spell(mPreviousCode)) == true && spell(mPreviousCode) != "true" &&
                   spell(mPreviousCode) != "false";
        }
        if (previous.Kind != TokenKind::Punctuator)
        {
            return false;
        }
        if (isGeneric(mPreviousCode) == true && previous.Symbol != Punctuator::Less)
        {
            return false;
        }
        return previous.Symbol != Punctuator::RightParenthesis && previous.Symbol != Punctuator::RightBracket &&
               (previous.Symbol != Punctuator::PlusPlus || mIsPreviousPrefix == true) &&
               (previous.Symbol != Punctuator::MinusMinus || mIsPreviousPrefix == true);
    }

    /// Whether a space separates the previous token from token `index` on one line.
    [[nodiscard]] bool needsSpace(usize index) const noexcept
    {
        if (mIsLineEmpty == true)
        {
            return false;
        }
        const Token& current = mTokens[index];
        if (current.Kind == TokenKind::Comment || isComment(mPreviousToken) == true)
        {
            return true;
        }
        const Token& previous = mTokens[mPreviousToken];
        const bool isPreviousPunctuator = previous.Kind == TokenKind::Punctuator;
        const bool isCurrentPunctuator = current.Kind == TokenKind::Punctuator;
        const Punctuator before = isPreviousPunctuator == true ? previous.Symbol : Punctuator::None;
        const Punctuator symbol = isCurrentPunctuator == true ? current.Symbol : Punctuator::None;
        const bool isInInitializerList = mBrackets.IsEmpty() == false && mBrackets.GetLast().IsBlock == false &&
                                         mBrackets.GetLast().Symbol == Punctuator::LeftBrace;
        if (symbol == Punctuator::Period && isInInitializerList == true &&
            (before == Punctuator::LeftBrace || before == Punctuator::Comma))
        {
            // A designated field: `{ .A = a, .B = b }`.
            return true;
        }
        if (symbol == Punctuator::Comma || symbol == Punctuator::Semicolon || symbol == Punctuator::RightParenthesis ||
            symbol == Punctuator::RightBracket || symbol == Punctuator::Period || symbol == Punctuator::ColonColon)
        {
            return false;
        }
        if (before == Punctuator::LeftParenthesis || before == Punctuator::LeftBracket ||
            before == Punctuator::Period || before == Punctuator::ColonColon)
        {
            return false;
        }
        if (mIsPreviousUnary == true)
        {
            return false;
        }
        if (isGeneric(mPreviousToken) == true && before == Punctuator::Less)
        {
            return false;
        }
        if (isGeneric(index) == true && symbol == Punctuator::Less && previous.Kind == TokenKind::Identifier &&
            internal::IsKeyword(spell(mPreviousToken)) == true)
        {
            // `template <...>` keeps its space; a type name does not (`Texture2D<float32x4>`).
            return true;
        }
        if (isGeneric(index) == true &&
            (symbol == Punctuator::Less || symbol == Punctuator::Greater || symbol == Punctuator::GreaterGreater))
        {
            return false;
        }
        const bool isPreviousGenericClose = isGeneric(mPreviousToken) == true && before != Punctuator::Less;
        const bool isPreviousOperand = previous.Kind == TokenKind::Identifier ||
                                       before == Punctuator::RightParenthesis || before == Punctuator::RightBracket ||
                                       isPreviousGenericClose == true;
        if (symbol == Punctuator::LeftParenthesis)
        {
            if (previous.Kind == TokenKind::Identifier)
            {
                const std::string_view word = spell(mPreviousToken);
                return internal::IsKeyword(word) == true && word != "static_assert";
            }
            return isPreviousOperand == false;
        }
        if (symbol == Punctuator::LeftBracket)
        {
            return isPreviousOperand == false && before != Punctuator::LeftBracket;
        }
        if (symbol == Punctuator::PlusPlus || symbol == Punctuator::MinusMinus)
        {
            return isPreviousOperand == false;
        }
        if (before == Punctuator::PlusPlus || before == Punctuator::MinusMinus)
        {
            return mIsPreviousPrefix == false;
        }
        if (symbol == Punctuator::Colon && index == mLastLabelColon)
        {
            return false;
        }
        if (before == Punctuator::LeftBrace && mBrackets.IsEmpty() == false && mBrackets.GetLast().IsBlock == false &&
            symbol == Punctuator::RightBrace)
        {
            // An empty initializer list stays `{}`.
            return false;
        }
        return true;
    }

    /// Indentation of a new line that starts with token `index`.
    [[nodiscard]] usize
    getLineIndent(usize index, bool isBlockOpen, bool isBlockClose, bool isCaseLabelStart) const noexcept
    {
        if (isBlockOpen == true || isBlockClose == true || isCaseLabelStart == true)
        {
            return getStatementIndent(isCaseLabelStart);
        }
        const bool isClosing = isPunctuator(index, Punctuator::RightParenthesis) == true ||
                               isPunctuator(index, Punctuator::RightBracket) == true ||
                               isPunctuator(index, Punctuator::RightBrace) == true;
        if (isClosing == true && mBrackets.IsEmpty() == false && mBrackets.GetLast().IsBlock == false)
        {
            // A closing bracket on its own line returns to the line that opened it.
            return mBrackets.GetLast().LineIndent;
        }
        if (isAtStatementBoundary() == true)
        {
            return getStatementIndent(false);
        }
        return getContinuationIndent();
    }

    /// @brief True when token `index` can follow the previous token without a space.
    ///
    /// Relexes the two spellings joined: `. 1` would become the number `.1`, `- -` the operator `--`
    /// and `/ /` a comment. A space is required whenever joining changes the tokens.
    [[nodiscard]] bool isJoinSafe(usize index) noexcept
    {
        if (mIsLineEmpty == true || mPreviousToken == NO_TOKEN_INDEX || isComment(index) == true ||
            isComment(mPreviousToken) == true)
        {
            return true;
        }
        const std::string_view left = spell(mPreviousToken);
        const std::string_view right = spell(index);
        mJoinScratch.Clear();
        if (mJoinScratch.TryAddRange(foundation::BorrowedView<const char>(left.data(), left.size())) == false ||
            mJoinScratch.TryAddRange(foundation::BorrowedView<const char>(right.data(), right.size())) == false)
        {
            // Keeping the space is always safe.
            return false;
        }
        internal::LexInput input;
        input.Text = std::string_view(mJoinScratch.GetData(), mJoinScratch.GetSize());
        input.FileIndex = 0;
        mJoinTokens.Clear();
        mJoinDiagnostics.Clear();
        usize dropped = 0;
        internal::DiagnosticSink scratchSink(mJoinDiagnostics, dropped);
        const internal::LexOutcome lexed = internal::LexText(input, mJoinTokens, scratchSink);
        return lexed == internal::LexOutcome::Complete && mJoinTokens.GetSize() == 2 &&
               mJoinTokens[0].SpellingSize == left.size();
    }

    // Function signatures have a return type before the name. Distinguish parameters from call arguments before layout.
    [[nodiscard]] bool isDeclaration(usize callee) const noexcept
    {
        if (callee == 0 || mLayout.Cells[callee - 1].IsDirective == true)
        {
            return false;
        }
        const usize before = callee - 1;
        return (mTokens[before].Kind == TokenKind::Identifier && spell(before) != "return") ||
               (isGeneric(before) == true && isPunctuator(before, Punctuator::Comma) == false);
    }

    void protect(usize offset, usize size) noexcept
    {
        if (mResult.ProtectedSpans.TryAdd(FormatSpan{offset, size}) == false)
        {
            mSink.ReportOutOfMemory();
            mHasFailed = true;
        }
    }

    void appendOriginalGap(usize index) noexcept
    {
        const Token& previous = mTokens[index - 1];
        const usize start = previous.SpellingOffset + previous.SpellingSize;
        (void)append(mText.substr(start, mTokens[index].SpellingOffset - start));
    }

    void emitToken(usize index) noexcept
    {
        const Token& token = mTokens[index];
        const bool isCode = token.Kind != TokenKind::Comment;
        const bool isOriginalBreak =
            mPreviousToken != NO_TOKEN_INDEX && token.Location.Line > mEndLines[mPreviousToken];
        const bool isTrailingComment = isCode == false && isOriginalBreak == false && mPreviousToken != NO_TOKEN_INDEX;

        // Classify brackets and labels before layout decisions use them.
        const bool isBlockOpen = isPunctuator(index, Punctuator::LeftBrace) == true && isBlockBrace() == true;
        const bool isBlockClose = isPunctuator(index, Punctuator::RightBrace) == true && mBrackets.IsEmpty() == false &&
                                  mBrackets.GetLast().IsBlock == true;
        const bool isCaseLabelStart =
            token.Kind == TokenKind::Identifier && (spell(index) == "case" || spell(index) == "default") &&
            isAtStatementBoundary() == true && mBrackets.IsEmpty() == false && mBrackets.GetLast().IsSwitchBody == true;
        if (isCaseLabelStart == true)
        {
            mIsInCaseLabel = true;
        }
        if (isPunctuator(index, Punctuator::Colon) == true && mIsInCaseLabel == true &&
            (mBrackets.IsEmpty() == true || mBrackets.GetLast().IsBlock == true))
        {
            mLastLabelColon = index;
            mIsInCaseLabel = false;
        }

        // A multiline initializer after `=` puts its `{` on its own line, at the indentation of the
        // line holding the `=`, as the repository's C++ initializer rule does.
        const bool isMultilineInitializer = isPunctuator(index, Punctuator::LeftBrace) == true &&
                                            isBlockOpen == false && mPreviousCode != NO_TOKEN_INDEX &&
                                            isPunctuator(mPreviousCode, Punctuator::Equal) == true &&
                                            isFollowedOnLaterLine(index) == true;
        // A token starts a line after a forced break, at a block brace, or where the author broke it.
        bool isNewLine = mPreviousToken != NO_TOKEN_INDEX && isTrailingComment == false &&
                         (mHasForcedBreak == true || isBlockOpen == true || isBlockClose == true ||
                          isOriginalBreak == true || isMultilineInitializer == true);
        // A '#' outside a directive must not start a line, where it would become one.
        if (isNewLine == true && isOriginalBreak == false &&
            (isPunctuator(index, Punctuator::Hash) == true || isPunctuator(index, Punctuator::HashHash) == true))
        {
            isNewLine = false;
        }
        // Keep `};` after a struct and `} while` after a do body on the closing line.
        if (isNewLine == true && mWasPreviousBlockClose == true && isOriginalBreak == false)
        {
            const bool isStructEnd = isPunctuator(index, Punctuator::Semicolon) == true;
            const bool isDoWhile =
                mWasPreviousDoBody == true && token.Kind == TokenKind::Identifier && spell(index) == "while";
            if (isStructEnd == true || isDoWhile == true)
            {
                isNewLine = false;
            }
        }

        if (isBlockClose == true)
        {
            mIsClosedDoBody = mBrackets.GetLast().IsDoBody;
            mBrackets.RemoveLast();
        }
        internal::LayoutCell& cell = mLayout.Cells[index];
        cell.IsBlockOpen = isBlockOpen;
        cell.IsLabelColon = index == mLastLabelColon;
        if (cell.IsPlanned == true)
        {
            isNewLine = cell.ShouldStartLine;
        }
        else
        {
            cell.IsBarrier = cell.IsVerbatim == true || cell.ShouldKeepBreaks == true || isCode == false ||
                             (mIndentation.ShouldKeepBlankLines == true && isOriginalBreak == true &&
                              token.Location.Line - mEndLines[mPreviousToken] >= MAX_LINE_BREAKS);
            cell.IsGeneric = isGeneric(index);
            cell.IsBlock = isBlockOpen == true || isBlockClose == true;
            cell.IsStatementStart = isAtStatementBoundary();
            cell.IsAttribute = token.Symbol == Punctuator::LeftBracket && cell.IsStatementStart == true;
            cell.IsUnary =
                (token.Symbol == Punctuator::Plus || token.Symbol == Punctuator::Minus) && isUnaryPosition() == true;
            if (isArgumentListStart(index) == true)
            {
                if (isGeneric(index - 1) == false)
                {
                    cell.Callee = index - 1;
                }
                cell.IsSignature = isDeclaration(cell.Callee);
                cell.IsCall = cell.IsSignature == false;
            }
            cell.HasSpace = needsSpace(index) == true || isJoinSafe(index) == false;
        }
        if (cell.IsVerbatim == true || cell.ShouldKeepBreaks == true)
        {
            isNewLine = isOriginalBreak;
            cell.ShouldStartLine = isNewLine;
        }
        if (cell.IsVerbatim == true)
        {
            appendOriginalGap(index);
            if (isNewLine == true)
            {
                mLineIndent = mColumn;
                cell.Indent = mColumn;
            }
        }
        else if (isNewLine == true)
        {
            const usize indent = cell.HasFixedIndent == true ? cell.Indent
                                 : isMultilineInitializer == true
                                     ? mLineIndent
                                     : getLineIndent(index, isBlockOpen, isBlockClose, isCaseLabelStart);
            startLine(index, indent);
            cell.ShouldStartLine = true;
            cell.Indent = indent;
        }
        else if (cell.HasSpace == true)
        {
            (void)append(" ");
            appendSpaces(mLayout.Paddings.IsEmpty() == true ? 0 : mLayout.Paddings[index]);
        }
        appendSpaces(cell.Padding);
        if (isNewLine == false && mBrackets.IsEmpty() == false && mBrackets.GetLast().IsBlock == false &&
            mLastOpenBracket != NO_TOKEN_INDEX && mPreviousToken == mLastOpenBracket)
        {
            mBrackets.GetLast().HasContentAfter = true;
        }

        (void)append(spell(index));
        mIsLineEmpty = false;
        mIsBlockJustOpened = false;
        mHasForcedBreak = false;
        mWasPreviousBlockClose = false;
        mWasPreviousDoBody = false;
        if (isCode == false)
        {
            mHasForcedBreak = isLineComment(index) == true;
            mPreviousToken = index;
            return;
        }
        if (isBlockClose == true)
        {
            mHasForcedBreak = true;
            mWasPreviousBlockClose = true;
            mWasPreviousDoBody = mIsClosedDoBody;
        }
        else
        {
            updateBrackets(index, isBlockOpen);
        }
        if (isPunctuator(index, Punctuator::Semicolon) == true && isInsideParentheses() == false)
        {
            mHasForcedBreak = true;
            mIsEnumPending = false;
        }
        if (index == mLastLabelColon)
        {
            mHasForcedBreak = true;
            // A label left open across the switch's `}` has no switch body to mark.
            if (mBrackets.IsEmpty() == false && mBrackets.GetLast().IsSwitchBody == true)
            {
                mBrackets.GetLast().IsInCaseBody = true;
            }
        }
        const bool isSign =
            isPunctuator(index, Punctuator::Minus) == true || isPunctuator(index, Punctuator::Plus) == true ||
            isPunctuator(index, Punctuator::Tilde) == true || isPunctuator(index, Punctuator::Exclamation) == true;
        const bool isIncrement =
            isPunctuator(index, Punctuator::PlusPlus) == true || isPunctuator(index, Punctuator::MinusMinus) == true;
        const bool isUnary = (isSign == true || isIncrement == true) && isUnaryPosition() == true;
        mIsPreviousUnary = isSign == true && isUnary == true;
        mIsPreviousPrefix = isIncrement == true && isUnary == true;
        mPreviousToken = index;
        mPreviousCode = index;
    }

    /// True when the next code token after `index` starts on a later source line.
    [[nodiscard]] bool isFollowedOnLaterLine(usize index) const noexcept
    {
        const usize next = getNextCode(index);
        return next < mTokens.GetSize() && mTokens[next].Location.Line > mEndLines[index];
    }

    [[nodiscard]] bool isInsideParentheses() const noexcept
    {
        for (const OpenBracket& bracket : mBrackets)
        {
            if (bracket.Symbol == Punctuator::LeftParenthesis)
            {
                return true;
            }
        }
        return false;
    }

    void updateBrackets(usize index, bool isBlockOpen) noexcept
    {
        const Token& token = mTokens[index];
        if (token.Kind != TokenKind::Punctuator)
        {
            if (token.Kind == TokenKind::Identifier)
            {
                const std::string_view word = spell(index);
                if (word == "switch")
                {
                    mIsSwitchPending = true;
                }
                else if (word == "do")
                {
                    mIsDoPending = true;
                }
                else if (word == "enum")
                {
                    mIsEnumPending = true;
                }
            }
            return;
        }
        switch (token.Symbol)
        {
            case Punctuator::LeftParenthesis:
            case Punctuator::LeftBracket:
            case Punctuator::LeftBrace: {
                if (mBrackets.GetSize() >= MAX_SYNTAX_DEPTH)
                {
                    mSink.ReportError(DiagnosticCode::SyntaxDepthLimit,
                                      token.Location,
                                      {},
                                      ComposeMessage("formatting exceeds ",
                                                     foundation::uint64{MAX_SYNTAX_DEPTH},
                                                     " levels. Split nested expressions into local values."));
                    mHasFailed = true;
                    return;
                }
                OpenBracket bracket;
                bracket.Symbol = token.Symbol;
                bracket.IsBlock = isBlockOpen;
                bracket.IsAttribute = token.Symbol == Punctuator::LeftBracket && isAtStatementBoundary() == true;
                bracket.AlignColumn = mColumn;
                bracket.LineIndent = mLineIndent;
                if (isBlockOpen == true)
                {
                    bracket.IsSwitchBody = mIsSwitchPending;
                    bracket.IsDoBody = mIsDoPending;
                    bracket.IsEnumBody = mIsEnumPending;
                    mIsSwitchPending = false;
                    mIsDoPending = false;
                    mIsEnumPending = false;
                    mHasForcedBreak = true;
                    mIsBlockJustOpened = true;
                }
                if (mBrackets.TryAdd(bracket) == false)
                {
                    mSink.ReportOutOfMemory();
                    mHasFailed = true;
                }
                mLastOpenBracket = index;
                return;
            }
            case Punctuator::RightParenthesis:
            case Punctuator::RightBracket:
            case Punctuator::RightBrace: {
                if (mBrackets.IsEmpty() == false && mBrackets.GetLast().IsBlock == false)
                {
                    if (mBrackets.GetLast().IsAttribute == true)
                    {
                        mLastAttributeClose = index;
                    }
                    mBrackets.RemoveLast();
                }
                return;
            }
            default:
                return;
        }
    }

    usize mLineIndent = 0;
    static constexpr usize NO_TOKEN_INDEX = ~usize{0};
    /// mIsGeneric value of the `>` that closes a `template <...>` header.
    static constexpr foundation::uint8 TEMPLATE_HEADER_CLOSE = 2;

    std::string_view mText;
    Indentation mIndentation;
    ShaderDialect mDialect;
    BindingLayout& mLayout;
    FormatResult& mResult;
    /// The source's first line break is CRLF, so added ones are too.
    bool mHasCrLf;
    internal::DiagnosticSink mSink;
    Array<Token> mTokens;
    Array<uint32> mEndLines;
    Array<foundation::uint8> mIsGeneric;
    Array<OpenBracket> mBrackets;
    Array<BindingGroup> mBindingGroups;
    Array<AlignedBinding> mAlignedBindings;
    Array<char> mOutput;
    Array<char> mJoinScratch;
    Array<Token> mJoinTokens;
    Array<Diagnostic> mJoinDiagnostics;
    usize mColumn = 0;
    usize mDirectiveDepth = 0;
    usize mPreviousToken = NO_TOKEN_INDEX;
    usize mPreviousCode = NO_TOKEN_INDEX;
    usize mLastLabelColon = NO_TOKEN_INDEX;
    usize mLastAttributeClose = NO_TOKEN_INDEX;
    usize mLastOpenBracket = NO_TOKEN_INDEX;
    bool mIsLineEmpty = true;
    bool mHasForcedBreak = false;
    bool mIsBlockJustOpened = false;
    bool mWasPreviousBlockClose = false;
    bool mWasPreviousDoBody = false;
    bool mIsClosedDoBody = false;
    bool mIsSwitchPending = false;
    bool mIsDoPending = false;
    /// An `enum` keyword was seen; the next block brace opens its body.
    bool mIsEnumPending = false;
    bool mIsInCaseLabel = false;
    bool mIsPreviousUnary = false;
    bool mIsPreviousPrefix = false;
    bool mHasFailed = false;
};

/// The widths of `style`, or of the Ludus preset without one.
[[nodiscard]] Indentation MakeIndentation(const FormatStyle* styleOrNull) noexcept
{
    return Indentation
    {
        .StyleOrNull = styleOrNull,
        .Block = internal::ReadStyleWidth(styleOrNull, "IndentWidth"),
        .Directive = internal::ReadStyleWidth(styleOrNull, "PPIndentWidth"),
        .ShouldKeepBlankLines = internal::ReadStyleWidth(styleOrNull, "MaxEmptyLinesToKeep") != 0,
        .Calls =
        {
            .Limit = internal::ReadStyleWidth(styleOrNull, "ColumnLimit"),
            .MaxAlignment = internal::ReadStyleWidth(styleOrNull, "Ludus.Wrapping.MaxAlignmentColumn"),
            .Continuation = internal::ReadStyleWidth(styleOrNull, "ContinuationIndentWidth"),
            .Tab = internal::ReadStyleWidth(styleOrNull, "TabWidth"),
        },
    };
}

Status PrintSource(std::string_view text,
                   const FormatStyle* styleOrNull,
                   const SelectionRequest* requestOrNull,
                   FormatResult& outResult) noexcept
{
    outResult = FormatResult{};
    const Indentation indentation = MakeIndentation(styleOrNull);
    if (indentation.Block == 0 || indentation.Calls.Continuation == 0 || indentation.Directive == 0 ||
        indentation.Calls.Tab == 0)
    {
        return Status::InvalidRequest;
    }
    BindingLayout layout;
    {
        Formatter formatter(text, indentation, ShaderDialect::Lusl, layout, outResult);
        const Status status = formatter.Run();
        bool shouldRender = false;
        if (status == Status::Ready && formatter.PlanLayout(shouldRender) == false)
        {
            outResult = FormatResult{};
            outResult.Outcome = Status::OutOfMemory;
            return Status::OutOfMemory;
        }
        if (shouldRender == false)
        {
            return status == Status::Ready ? formatter.Publish(requestOrNull) : status;
        }
    }
    outResult = FormatResult{};
    Formatter aligned(text, indentation, ShaderDialect::Lusl, layout, outResult);
    const Status status = aligned.Run();
    return status == Status::Ready ? aligned.Publish(requestOrNull) : status;
}

[[nodiscard]] bool IsUsable(foundation::BorrowedView<const char> text, const FormatStyle& style) noexcept
{
    return text.IsValid() == true && style.Outcome == Status::Ready && style.Dialect == ShaderDialect::Lusl;
}

[[nodiscard]] std::string_view ViewText(foundation::BorrowedView<const char> text) noexcept
{
    return text.IsEmpty() == true ? std::string_view{} : std::string_view(text.GetDataOrNull(), text.GetSize());
}

/// True when `offset` is within `text` and does not split a UTF-8 sequence.
[[nodiscard]] bool IsBoundary(std::string_view text, usize offset) noexcept
{
    constexpr foundation::uint8 SEQUENCE_MASK = 0xC0U;
    constexpr foundation::uint8 CONTINUATION = 0x80U;
    return offset == text.size() ||
           (offset < text.size() && (static_cast<foundation::uint8>(text[offset]) & SEQUENCE_MASK) != CONTINUATION);
}

/// True for at least one selection, each inside `text` and on UTF-8 boundaries.
[[nodiscard]] bool AreSelectionsValid(std::string_view text,
                                      foundation::BorrowedView<const FormatSpan> selections) noexcept
{
    bool isValid = selections.IsValid() == true && selections.IsEmpty() == false;
    for (usize i = 0; isValid == true && i < selections.GetSize(); ++i)
    {
        const FormatSpan& selection = selections[i];
        isValid = IsBoundary(text, selection.Offset) == true && selection.Size <= text.size() - selection.Offset &&
                  IsBoundary(text, selection.Offset + selection.Size) == true;
    }
    return isValid;
}
} // namespace

Status FormatSource(std::string_view text, FormatResult& outResult) noexcept
{
    return PrintSource(text, nullptr, nullptr, outResult);
}

Status
FormatSource(foundation::BorrowedView<const char> text, const FormatStyle& style, FormatResult& outResult) noexcept
{
    if (IsUsable(text, style) == false)
    {
        outResult = FormatResult{};
        return Status::InvalidRequest;
    }
    return PrintSource(ViewText(text), &style, nullptr, outResult);
}

Status FindAutomaticFormatTargets(foundation::BorrowedView<const char> text,
                                  foundation::BorrowedView<const char> saved,
                                  ShaderDialect dialect,
                                  AutomaticFormatScope scope,
                                  usize typedOffset,
                                  Array<FormatSpan>& outTargets) noexcept
{
    if (text.IsValid() == false || saved.IsValid() == false)
    {
        return Status::InvalidRequest;
    }
    const auto collect = [dialect, scope, typedOffset](std::string_view source,
                                                       Array<internal::FormatSection>& outSections) {
        BindingLayout classified;
        FormatResult result;
        Formatter formatter(source, MakeIndentation(nullptr), dialect, classified, result);
        const Status status = formatter.Run();
        return status == Status::Ready ? formatter.CollectSections(scope, typedOffset, outSections) : status;
    };
    Array<internal::FormatSection> before;
    Array<internal::FormatSection> after;
    if (scope != AutomaticFormatScope::Typed && saved.IsEmpty() == false)
    {
        const Status status = collect(ViewText(saved), before);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    const Status status = collect(ViewText(text), after);
    return status == Status::Ready ? internal::SelectChangedSections(before, after, outTargets) : status;
}

Status FormatSelections(foundation::BorrowedView<const char> text,
                        const FormatStyle& style,
                        foundation::BorrowedView<const FormatSpan> selections,
                        FormatRefusal& outRefusal,
                        FormatResult& outResult) noexcept
{
    outRefusal = FormatRefusal{};
    const bool isUsable = IsUsable(text, style);
    const std::string_view source = isUsable == true ? ViewText(text) : std::string_view{};
    if (isUsable == false || AreSelectionsValid(source, selections) == false)
    {
        outResult = FormatResult{};
        return Status::InvalidRequest;
    }
    const SelectionRequest request =
    {
        .Selections = selections,
        .Refusal = outRefusal,
    };
    return PrintSource(source, &style, &request, outResult);
}

Status FormatSlangSelections(foundation::BorrowedView<const char> text,
                             foundation::BorrowedView<const char> layout,
                             foundation::BorrowedView<const FormatSpan> selections,
                             FormatRefusal& outRefusal,
                             FormatResult& outResult) noexcept
{
    outRefusal = FormatRefusal{};
    outResult = FormatResult{};
    if (text.IsValid() == false || layout.IsValid() == false || layout.GetSize() > shader_compiler::MAX_SOURCE_BYTES ||
        AreSelectionsValid(ViewText(text), selections) == false)
    {
        return Status::InvalidRequest;
    }
    const SelectionRequest request =
    {
        .Selections = selections,
        .Refusal = outRefusal,
    };
    // The printer only classifies tokens here, so its own style does not matter.
    BindingLayout classified;
    Formatter formatter(ViewText(text), MakeIndentation(nullptr), ShaderDialect::Slang, classified, outResult);
    const Status status = formatter.Run();
    return status == Status::Ready ? formatter.PublishLayout(ViewText(layout), request) : status;
}
} // namespace ludus::tooling::shader_language
