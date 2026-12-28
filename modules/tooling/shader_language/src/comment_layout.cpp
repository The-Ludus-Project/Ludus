#include "internal/comment_layout.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/tooling/shader_compiler/compiler.hpp>

namespace ludus::tooling::shader_language::internal
{
namespace
{
constexpr std::string_view LINE = "//";
constexpr std::string_view DOCUMENTATION = "///";
constexpr std::string_view PARAMETER = "@param";

[[nodiscard]] std::string_view GetPrefix(std::string_view text) noexcept
{
    if (text.starts_with(DOCUMENTATION) == true)
    {
        return DOCUMENTATION;
    }
    return text.starts_with(LINE) == true ? LINE : std::string_view{};
}

[[nodiscard]] std::string_view TakeWord(std::string_view& inoutText) noexcept
{
    const usize start = inoutText.find_first_not_of(" \t\r");
    if (start == std::string_view::npos)
    {
        inoutText = {};
        return {};
    }
    inoutText.remove_prefix(start);
    const std::string_view word = inoutText.substr(0, inoutText.find_first_of(" \t\r"));
    inoutText.remove_prefix(word.size());
    return word;
}

class Words final
{
public:
    Words(const FormatInput& input, usize first, usize end) noexcept : mInput(input), mNext(first), mEnd(end) {}

    [[nodiscard]] std::string_view Next() noexcept
    {
        for (;;)
        {
            const std::string_view word = TakeWord(mLine);
            if (word.empty() == false || mNext == mEnd)
            {
                return word;
            }
            mLine = mInput.Spell(mNext++);
            mLine.remove_prefix(GetPrefix(mLine).size());
        }
    }

private:
    const FormatInput& mInput;
    usize mNext;
    usize mEnd;
    std::string_view mLine;
};

// Rewriting only known prose is intentional. In particular, a single fence, table row, URL,
// hard break or diagram makes its entire contiguous group opaque, including any plain-looking rows.
[[nodiscard]] bool IsProse(std::string_view body, bool isDocumentation, bool hasTag) noexcept
{
    if (body.ends_with('\r') == true)
    {
        body.remove_suffix(1);
    }
    if (body.empty() == true)
    {
        return true;
    }
    if (body.front() != ' ' || body.ends_with("  ") == true ||
        body.find_first_of("\t|`\\{};#<>") != std::string_view::npos || body.contains("//") == true ||
        body.contains("www.") == true || body.contains("---") == true || body.contains("===") == true ||
        body.contains("~~~") == true || body.find_first_not_of(" -_=*.+~:") == std::string_view::npos)
    {
        return false;
    }
    if (hasTag == false && body.starts_with("  ") == true)
    {
        return false;
    }
    const std::string_view first = TakeWord(body);
    if (first.empty() == true || first == "-" || first == "+" || first == "*" || first.starts_with('/') == true ||
        (first.front() >= '0' && first.front() <= '9' &&
         (first.ends_with('.') == true || first.ends_with(')') == true)))
    {
        return false;
    }
    if (first.starts_with('@') == true)
    {
        if (isDocumentation == false || (first != PARAMETER && first != "@return" && first != "@brief" &&
                                         first != "@note" && first != "@warning" && first != "@pre"))
        {
            return false;
        }
        if (first == PARAMETER && TakeWord(body).empty() == true)
        {
            return false;
        }
    }
    return body.contains('@') == false && (hasTag == true || body.contains("  ") == false);
}

struct Padding final
{
    usize Index;
    usize Column;
    usize Width;
    usize Spaces;
    bool IsMacro;
};

/// Only one-token object replacements qualify. Never introduce a space at a function-like
/// macro's opening parenthesis or change any byte within a logical continuation.
[[nodiscard]] bool IsSimpleValue(const FormatInput& input, usize index) noexcept
{
    constexpr usize VALUE_INDEX = 3;
    const Array<Token>& tokens = input.Tokens;
    if (index < VALUE_INDEX || tokens[index - VALUE_INDEX].Symbol != Punctuator::Hash ||
        input.Spell(index - 2) != "define" || tokens[index - 1].Kind != TokenKind::Identifier ||
        (tokens[index].Kind != TokenKind::Number && tokens[index].Kind != TokenKind::Identifier) ||
        tokens[index].Location.Line != tokens[index - VALUE_INDEX].Location.Line ||
        (index + 1 < tokens.GetSize() && tokens[index + 1].IsAtLineStart == false))
    {
        return false;
    }
    return true;
}

class CommentWriter final
{
public:
    CommentWriter(const FormatInput& input,
                  const Array<LayoutCell>& cells,
                  const CallStyle& style,
                  Array<char>& outText,
                  Array<ProseChange>& outChanges) noexcept
        : mInput(input), mCells(cells), mStyle(style), mText(outText), mChanges(outChanges)
    {
    }

    [[nodiscard]] Status Run(bool canReflow) noexcept
    {
        if (planPadding() == false)
        {
            return Status::OutOfMemory;
        }
        const bool shouldReflow = canReflow == true && mStyle.Limit != 0 && option("ReflowComments") == "Always";
        const bool shouldDocument = option("Ludus.Comments.ReflowDocumentation") == "true";
        usize next = 0;
        for (usize i = 0; i < mCells.GetSize() && mStatus == Status::Ready; ++i)
        {
            const Token& token = mInput.Tokens[i];
            if (next < mPadding.GetSize() && mPadding[next].Index == i)
            {
                const Padding& padding = mPadding[next++];
                const Token& previous = mInput.Tokens[i - 1];
                const usize start = previous.SpellingOffset + previous.SpellingSize;
                if (token.SpellingOffset - start != padding.Spaces)
                {
                    copyUntil(start);
                    spaces(padding.Spaces);
                    mCopied = token.SpellingOffset;
                }
            }
            if (shouldReflow == false || isStandalone(i) == false)
            {
                continue;
            }
            const std::string_view prefix = GetPrefix(mInput.Spell(i));
            if (prefix.empty() == true || (prefix == DOCUMENTATION && shouldDocument == false))
            {
                continue;
            }
            usize end = i + 1;
            while (end < mCells.GetSize() && isStandalone(end) == true &&
                   mInput.Tokens[end].Location.Line == mInput.Tokens[end - 1].Location.Line + 1 &&
                   GetPrefix(mInput.Spell(end)) == prefix)
            {
                ++end;
            }
            paragraph(i, end, prefix);
            i = end - 1;
        }
        if (mCopied != 0)
        {
            copyUntil(mInput.Text.size());
        }
        return mStatus;
    }

private:
    [[nodiscard]] LUDUS_INLINE std::string_view option(std::string_view key) const noexcept
    {
        return ReadStyleValue(mInput.StyleOrNull, key);
    }

    [[nodiscard]] LUDUS_INLINE bool isStandalone(usize index) const noexcept
    {
        const LayoutCell& cell = mCells[index];
        const Token& token = mInput.Tokens[index];
        return token.Kind == TokenKind::Comment && token.IsAtLineStart == true && cell.IsDirective == false &&
               cell.IsVerbatim == false && cell.ShouldKeepBreaks == false && cell.IsMarker == false;
    }

    [[nodiscard]] bool planPadding() noexcept
    {
        const bool shouldAlignComments = option("AlignTrailingComments.Kind") == "Always";
        const bool shouldAlignMacros = option("AlignConsecutiveMacros") == "Consecutive";
        const usize requested = ReadStyleWidth(mInput.StyleOrNull, "SpacesBeforeTrailingComments");
        const usize gap = requested == 0 ? 1 : requested;
        const Array<Token>& tokens = mInput.Tokens;
        for (usize i = 1; i < tokens.GetSize(); ++i)
        {
            const Token& token = tokens[i];
            const LayoutCell& cell = mCells[i];
            if (cell.IsVerbatim == true || token.IsAtLineStart == true)
            {
                continue;
            }
            const bool isMacro = cell.IsDirective;
            if (isMacro == true)
            {
                if (shouldAlignMacros == false || IsSimpleValue(mInput, i) == false)
                {
                    continue;
                }
            }
            else if (token.Kind != TokenKind::Comment || mInput.Spell(i).starts_with(LINE) == false)
            {
                continue;
            }
            const usize lineStart = token.SpellingOffset + 1 - token.Location.Column;
            const usize end = tokens[i - 1].SpellingOffset + tokens[i - 1].SpellingSize;
            if (end < lineStart)
            {
                continue;
            }
            const usize column = AdvanceColumn(mInput.Text.substr(lineStart, end - lineStart), 0, mStyle.Tab);
            const usize width = AdvanceColumn(mInput.Spell(i), 0, mStyle.Tab);
            if (mPadding.TryAdd(
                    Padding{i, column, width, isMacro == true ? token.SpellingOffset - end : gap, isMacro}) == false)
            {
                return false;
            }
        }
        usize first = 0;
        while (first < mPadding.GetSize())
        {
            const bool isMacro = mPadding[first].IsMacro;
            usize end = first + 1;
            usize column = mPadding[first].Column;
            usize width = mPadding[first].Width;
            while (end < mPadding.GetSize() && mPadding[end].IsMacro == isMacro &&
                   tokens[mPadding[end].Index].Location.Line == tokens[mPadding[end - 1].Index].Location.Line + 1)
            {
                const Padding& row = mPadding[end++];
                column = row.Column > column ? row.Column : column;
                width = row.Width > width ? row.Width : width;
            }
            const usize target = column + (isMacro == true ? 1 : gap);
            if (end > first + 1 && (isMacro == true || shouldAlignComments == true) &&
                (mStyle.Limit == 0 || target + width <= mStyle.Limit))
            {
                for (usize i = first; i < end; ++i)
                {
                    mPadding[i].Spaces = target - mPadding[i].Column;
                }
            }
            first = end;
        }
        return true;
    }

    void append(std::string_view text) noexcept
    {
        if (mStatus != Status::Ready)
        {
            return;
        }
        if (text.size() > shader_compiler::MAX_SOURCE_BYTES - mText.GetSize())
        {
            mStatus = Status::Failed;
        }
        else if (mText.TryAddRange(BorrowedView<const char>(text.data(), text.size())) == false)
        {
            mStatus = Status::OutOfMemory;
        }
    }

    void copyUntil(usize end) noexcept
    {
        append(mInput.Text.substr(mCopied, end - mCopied));
    }

    void spaces(usize count) noexcept
    {
        if (count > shader_compiler::MAX_SOURCE_BYTES - mText.GetSize())
        {
            mStatus = Status::Failed;
            return;
        }
        for (usize i = 0; i < count && mStatus == Status::Ready; ++i)
        {
            append(" ");
        }
    }

    // Wrapping ordinary words must never manufacture an instruction on the next request.
    [[nodiscard]] bool containsMarker(std::string_view text) const noexcept
    {
        const std::string_view off = option("Ludus.Overrides.Disable");
        const std::string_view on = option("Ludus.Overrides.Enable");
        const std::string_view skip = option("Ludus.Overrides.SkipNext");
        const std::string_view keep = option("Ludus.Overrides.KeepLineBreaksNext");
        while (text.empty() == false)
        {
            const usize size = text.find('\n');
            std::string_view line = text.substr(0, size);
            if (line.ends_with('\r') == true)
            {
                line.remove_suffix(1);
            }
            const usize start = line.find_first_not_of(' ');
            if (start != std::string_view::npos)
            {
                line.remove_prefix(start);
            }
            if (line == off || line == on || line == skip || line == keep)
            {
                return true;
            }
            if (size == std::string_view::npos)
            {
                break;
            }
            text.remove_prefix(size + 1);
        }
        return false;
    }

    void paragraph(usize first, usize end, std::string_view prefix) noexcept
    {
        const bool isDocumentation = prefix == DOCUMENTATION;
        const Token& start = mInput.Tokens[first];
        const usize indent = start.Location.Column - 1;
        usize longest = 0;
        bool hasTag = false;
        bool hasWords = false;
        for (usize i = first; i < end; ++i)
        {
            std::string_view body = mInput.Spell(i).substr(prefix.size());
            if (IsProse(body, isDocumentation, hasTag) == false)
            {
                return;
            }
            const std::string_view word = TakeWord(body);
            hasWords = hasWords == true || body.empty() == false;
            if (word.starts_with('@') == true)
            {
                hasTag = true;
                if (word == PARAMETER)
                {
                    const usize length = AdvanceColumn(TakeWord(body), 0, mStyle.Tab);
                    longest = length > longest ? length : longest;
                }
            }
        }
        if (hasWords == false)
        {
            return;
        }
        const bool shouldAlign = option("Ludus.Comments.AlignParameterDescriptions") == "true";
        const bool shouldSeparate = option("Ludus.Comments.SeparateDocumentationSections") == "true";
        copyUntil(start.SpellingOffset);
        const usize offset = mText.GetSize();
        append(prefix);
        usize lines = 1;
        const usize margin = indent + prefix.size();
        usize column = margin;
        usize hanging = 0;
        bool wasParameter = false;
        const bool hasCrLf = mInput.Spell(first).ends_with('\r');
        const auto newLine = [&]() {
            append(hasCrLf == true ? "\r\n" : "\n");
            spaces(indent);
            append(prefix);
            ++lines;
            column = margin;
        };
        for (usize i = first; i < end && mStatus == Status::Ready; ++i)
        {
            std::string_view body = mInput.Spell(i).substr(prefix.size());
            std::string_view word = TakeWord(body);
            if (word.empty() == true)
            {
                if (i != first)
                {
                    newLine();
                }
                hanging = 0;
                wasParameter = false;
                continue;
            }
            if (i != first && column == margin)
            {
                newLine();
            }
            if (word.front() == '@')
            {
                const bool isParameter = word == PARAMETER;
                if (column != margin)
                {
                    if (shouldSeparate == true && (wasParameter == false || isParameter == false))
                    {
                        newLine();
                    }
                    newLine();
                }
                append(" ");
                append(word);
                column += word.size() + 1;
                hanging = column - margin;
                if (isParameter == true)
                {
                    const std::string_view name = TakeWord(body);
                    append(" ");
                    append(name);
                    column = AdvanceColumn(name, column + 1, mStyle.Tab);
                    hanging = shouldAlign == true ? PARAMETER.size() + 2 + longest : column - margin;
                }
                wasParameter = isParameter;
                word = TakeWord(body);
            }
            while (word.empty() == false && mStatus == Status::Ready)
            {
                const usize width = AdvanceColumn(word, 0, mStyle.Tab);
                if (column > margin + hanging && column + 1 + width > mStyle.Limit)
                {
                    newLine();
                }
                const usize padding = column < margin + hanging ? margin + hanging - column : 0;
                spaces(padding + 1);
                append(word);
                column += padding + 1 + width;
                word = TakeWord(body);
            }
        }
        // The final carriage return belongs to the line comment token. Its LF is in the next gap.
        if (mInput.Spell(end - 1).ends_with('\r') == true)
        {
            append("\r");
        }
        const Token& last = mInput.Tokens[end - 1];
        mCopied = last.SpellingOffset + last.SpellingSize;
        if (mStatus != Status::Ready)
        {
            return;
        }
        const std::string_view candidate(mText.GetData() + offset, mText.GetSize() - offset);
        const std::string_view original = mInput.Text.substr(start.SpellingOffset, mCopied - start.SpellingOffset);
        if (candidate == original)
        {
            return;
        }
        if (containsMarker(candidate) == true)
        {
            if (mText.TryResize(offset) == false)
            {
                mStatus = Status::OutOfMemory;
                return;
            }
            append(original);
            return;
        }
        if (mChanges.TryAdd(ProseChange{first, end, lines}) == false)
        {
            mStatus = Status::OutOfMemory;
        }
    }

    const FormatInput& mInput;
    const Array<LayoutCell>& mCells;
    const CallStyle& mStyle;
    Array<char>& mText;
    Array<ProseChange>& mChanges;
    Array<Padding> mPadding;
    Status mStatus = Status::Ready;
    usize mCopied = 0;
};
} // namespace

Status FormatComments(const FormatInput& input,
                      const Array<LayoutCell>& cells,
                      const CallStyle& style,
                      bool canReflow,
                      Array<char>& outText,
                      Array<ProseChange>& outChanges) noexcept
{
    return CommentWriter(input, cells, style, outText, outChanges).Run(canReflow);
}

bool HasSameWords(const FormatInput& original,
                  const FormatInput& printed,
                  const ProseChange& change,
                  usize replacement) noexcept
{
    if (change.Lines > printed.Tokens.GetSize() - replacement)
    {
        return false;
    }
    const std::string_view prefix = GetPrefix(original.Spell(change.First));
    const usize end = replacement + change.Lines;
    for (usize i = replacement; i < end; ++i)
    {
        if (printed.Tokens[i].Kind != TokenKind::Comment || printed.Tokens[i].IsAtLineStart == false ||
            GetPrefix(printed.Spell(i)) != prefix)
        {
            return false;
        }
    }
    Words before(original, change.First, change.End);
    Words after(printed, replacement, end);
    for (;;)
    {
        const std::string_view word = before.Next();
        if (word != after.Next())
        {
            return false;
        }
        if (word.empty() == true)
        {
            return true;
        }
    }
}
} // namespace ludus::tooling::shader_language::internal
