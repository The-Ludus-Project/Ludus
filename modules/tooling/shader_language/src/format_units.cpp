#include "internal/format_units.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/tooling/shader_language/limits.hpp>

namespace ludus::tooling::shader_language::internal
{
namespace
{
using foundation::Array;
using foundation::StaticArray;
using foundation::uint8;
using foundation::usize;

/// Deepest nesting of units. The printer bounds braces by MAX_SYNTAX_DEPTH; this also bounds
/// `if (a) if (b) ...` without braces. Deeper code becomes one incomplete unit.
constexpr usize MAX_UNIT_DEPTH = MAX_SYNTAX_DEPTH * 2;

/// What the units between two braces are.
enum class UnitScope : uint8
{
    Declarations,
    Statements,
    Enumerators,
};

// Every parse function takes the unit or parent it fills, then the token where it starts: separate usize
// index spaces whose parameter names say which is which.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
class UnitBuilder final
{
public:
    UnitBuilder(std::string_view text,
                const Array<Token>& tokens,
                const Array<LayoutCell>& cells,
                FormatUnits& outUnits) noexcept
        : mText(text), mTokens(tokens), mCells(cells), mResult(outUnits)
    {
    }

    [[nodiscard]] bool Run() noexcept
    {
        mResult.Units.Clear();
        mResult.Leaves.Clear();
        usize index = 0;
        while (index < mTokens.GetSize() && mHasFailed == false)
        {
            index = parseSiblings(NO_FORMAT_UNIT, index, UnitScope::Declarations, 0);
            if (index < mTokens.GetSize())
            {
                // A `}` that closes nothing.
                const usize unit = addUnit(index, NO_FORMAT_UNIT, UnitScope::Declarations);
                if (mHasFailed == false)
                {
                    close(unit, index, false);
                }
                ++index;
            }
        }
        return mHasFailed == false && finish() == true;
    }

private:
    [[nodiscard]] bool isPunctuator(usize index, Punctuator symbol) const noexcept
    {
        return index < mTokens.GetSize() && mTokens[index].Kind == TokenKind::Punctuator &&
               mTokens[index].Symbol == symbol;
    }

    [[nodiscard]] bool isComment(usize index) const noexcept
    {
        return index < mTokens.GetSize() && mTokens[index].Kind == TokenKind::Comment;
    }

    [[nodiscard]] bool isDirective(usize index) const noexcept
    {
        return index < mTokens.GetSize() && mCells[index].IsDirective == true;
    }

    [[nodiscard]] bool isBlockOpen(usize index) const noexcept
    {
        return index < mTokens.GetSize() && mCells[index].IsBlockOpen == true;
    }

    [[nodiscard]] bool isWord(usize index, std::string_view word) const noexcept
    {
        return index < mTokens.GetSize() && mTokens[index].Kind == TokenKind::Identifier &&
               mText.substr(mTokens[index].SpellingOffset, mTokens[index].SpellingSize) == word;
    }

    /// First token from `index` on that is neither a comment nor part of a directive.
    [[nodiscard]] usize skipTrivia(usize index) const noexcept
    {
        while (isComment(index) == true || isDirective(index) == true)
        {
            ++index;
        }
        return index;
    }

    [[nodiscard]] usize addUnit(usize first, usize parent, UnitScope scope) noexcept
    {
        FormatUnit unit;
        unit.First = first;
        unit.Last = first;
        unit.Parent = parent;
        unit.IsDeclaration = scope != UnitScope::Statements;
        if (mResult.Units.TryAdd(unit) == false)
        {
            mHasFailed = true;
            return NO_FORMAT_UNIT;
        }
        return mResult.Units.GetSize() - 1;
    }

    void close(usize unit, usize last, bool isComplete) noexcept
    {
        FormatUnit& closed = mResult.Units[unit];
        closed.Last = last > closed.First ? last : closed.First;
        closed.IsComplete = closed.IsComplete == true && isComplete == true;
    }

    /// Parse units until a `}` that this level does not open, or the end.
    [[nodiscard]] usize parseSiblings(usize parent, usize index, UnitScope scope, usize depth) noexcept
    {
        bool hasSibling = false;
        while (index < mTokens.GetSize() && mHasFailed == false)
        {
            if (isDirective(index) == true)
            {
                index = parseDirective(index, parent, scope);
                hasSibling = false;
                continue;
            }
            if (isPunctuator(index, Punctuator::RightBrace) == true)
            {
                return index;
            }
            if (isComment(index) == true)
            {
                const bool isAttached = hasSibling == true && mTokens[index].IsAtLineStart == false;
                const usize next = index + 1;
                const bool isLeading = isAttached == false && next < mTokens.GetSize() &&
                                       mTokens[next].IsAtLineStart == false && isComment(next) == false &&
                                       isDirective(next) == false &&
                                       isPunctuator(next, Punctuator::RightBrace) == false;
                const usize unit = addUnit(index, parent, scope);
                if (mHasFailed == false)
                {
                    mResult.Units[unit].IsAttached = isAttached;
                    mResult.Units[unit].IsLeading = isLeading;
                }
                hasSibling = isAttached;
                ++index;
                continue;
            }
            index = parseUnit(parent, index, scope, depth);
            hasSibling = true;
        }
        return index;
    }

    [[nodiscard]] usize parseDirective(usize index, usize parent, UnitScope scope) noexcept
    {
        const usize unit = addUnit(index, parent, scope);
        usize end = index + 1;
        while (isDirective(end) == true && mTokens[end].IsAtLineStart == false)
        {
            ++end;
        }
        if (mHasFailed == false)
        {
            close(unit, end - 1, true);
        }
        return end;
    }

    /// Parse one unit that starts at `index`; return the token after it.
    [[nodiscard]] usize parseUnit(usize parent, usize index, UnitScope scope, usize depth) noexcept
    {
        const usize unit = addUnit(index, parent, scope);
        if (mHasFailed == true)
        {
            return mTokens.GetSize();
        }
        usize cursor = skipTrivia(index);
        while (isPunctuator(cursor, Punctuator::LeftBracket) == true)
        {
            cursor = skipTrivia(skipBrackets(unit, cursor));
        }
        if (depth >= MAX_UNIT_DEPTH)
        {
            mResult.Units[unit].IsComplete = false;
            return parsePlain(unit, cursor, scope, depth);
        }
        // A header can hold statements for the function that includes it, so look for them at file level too.
        if (scope != UnitScope::Enumerators)
        {
            if (isBlockOpen(cursor) == true)
            {
                return parseBraces(unit, cursor, scope, depth);
            }
            if (isWord(cursor, "if") == true)
            {
                return parseConditional(unit, cursor, depth);
            }
            if (isWord(cursor, "for") == true || isWord(cursor, "while") == true || isWord(cursor, "switch") == true)
            {
                const usize end = parseBody(unit, skipCondition(unit, cursor + 1), depth);
                close(unit, end - 1, true);
                return end;
            }
            if (isWord(cursor, "do") == true)
            {
                return parseDo(unit, cursor, depth);
            }
            if (isWord(cursor, "case") == true || isWord(cursor, "default") == true)
            {
                return parseLabel(unit, cursor);
            }
        }
        return parsePlain(unit, cursor, scope, depth);
    }

    /// Return the token after the bracket pair at `index`, or the end when it is not closed.
    [[nodiscard]] usize skipBrackets(usize unit, usize index) noexcept
    {
        usize nesting = 0;
        while (index < mTokens.GetSize())
        {
            if (isDirective(index) == false && mTokens[index].Kind == TokenKind::Punctuator)
            {
                const Punctuator symbol = mTokens[index].Symbol;
                if (isBlockOpen(index) == true)
                {
                    break;
                }
                if (isOpening(symbol) == true)
                {
                    ++nesting;
                }
                else if (isClosing(symbol) == true && --nesting == 0)
                {
                    return index + 1;
                }
            }
            ++index;
        }
        mResult.Units[unit].IsComplete = false;
        return index;
    }

    [[nodiscard]] static bool isOpening(Punctuator symbol) noexcept
    {
        return symbol == Punctuator::LeftParenthesis || symbol == Punctuator::LeftBracket ||
               symbol == Punctuator::LeftBrace;
    }

    [[nodiscard]] static bool isClosing(Punctuator symbol) noexcept
    {
        return symbol == Punctuator::RightParenthesis || symbol == Punctuator::RightBracket ||
               symbol == Punctuator::RightBrace;
    }

    /// Return the token after the parenthesized header that follows a control keyword.
    [[nodiscard]] usize skipCondition(usize unit, usize index) noexcept
    {
        const usize open = skipTrivia(index);
        if (isPunctuator(open, Punctuator::LeftParenthesis) == true)
        {
            return skipBrackets(unit, open);
        }
        mResult.Units[unit].IsComplete = false;
        return index;
    }

    /// Parse the statement or braces that a control keyword governs.
    [[nodiscard]] usize parseBody(usize unit, usize index, usize depth) noexcept
    {
        const usize body = skipTrivia(index);
        if (isBlockOpen(body) == true)
        {
            return parseBlockBody(unit, body, UnitScope::Statements, depth);
        }
        if (body >= mTokens.GetSize() || isPunctuator(body, Punctuator::RightBrace) == true)
        {
            mResult.Units[unit].IsComplete = false;
            return index;
        }
        return parseUnit(unit, body, UnitScope::Statements, depth + 1);
    }

    [[nodiscard]] usize parseConditional(usize unit, usize index, usize depth) noexcept
    {
        // An `else if` continues the chain instead of nesting, however long it is.
        usize end = index;
        bool isChained = true;
        while (isChained == true && mHasFailed == false)
        {
            usize condition = skipTrivia(index + 1);
            if (isWord(condition, "constexpr") == true)
            {
                ++condition;
            }
            end = parseBody(unit, skipCondition(unit, condition), depth);
            const usize next = skipTrivia(end);
            isChained = isWord(next, "else") == true;
            if (isChained == true)
            {
                index = skipTrivia(next + 1);
                if (isWord(index, "if") == false)
                {
                    end = parseBody(unit, next + 1, depth);
                    isChained = false;
                }
            }
        }
        if (mHasFailed == false)
        {
            close(unit, end - 1, true);
        }
        return end;
    }

    [[nodiscard]] usize parseDo(usize unit, usize index, usize depth) noexcept
    {
        usize end = parseBody(unit, index + 1, depth);
        if (mHasFailed == true)
        {
            return mTokens.GetSize();
        }
        const usize condition = skipTrivia(end);
        bool isComplete = false;
        if (isWord(condition, "while") == true)
        {
            end = skipCondition(unit, condition + 1);
            const usize terminator = skipTrivia(end);
            isComplete = isPunctuator(terminator, Punctuator::Semicolon) == true;
            end = isComplete == true ? terminator + 1 : end;
        }
        close(unit, end - 1, isComplete);
        return end;
    }

    [[nodiscard]] usize parseLabel(usize unit, usize index) noexcept
    {
        usize end = index;
        while (end < mTokens.GetSize() && mCells[end].IsLabelColon == false && isBlockOpen(end) == false &&
               isPunctuator(end, Punctuator::Semicolon) == false && isPunctuator(end, Punctuator::RightBrace) == false)
        {
            ++end;
        }
        const bool isComplete = end < mTokens.GetSize() && mCells[end].IsLabelColon == true;
        const usize next = isComplete == true || isPunctuator(end, Punctuator::Semicolon) == true ? end + 1 : end;
        close(unit, next - 1, isComplete);
        return next;
    }

    /// Parse `{ ... }` as the braces of `unit` itself; return the token after them.
    [[nodiscard]] usize parseBraces(usize unit, usize open, UnitScope scope, usize depth) noexcept
    {
        const usize end = parseSiblings(unit, open + 1, scope, depth + 1);
        if (mHasFailed == true)
        {
            return mTokens.GetSize();
        }
        const bool isClosed = end < mTokens.GetSize();
        close(unit, isClosed == true ? end : end - 1, isClosed);
        return isClosed == true ? end + 1 : end;
    }

    /// Parse the braces of a function, struct or control statement as a child unit.
    [[nodiscard]] usize parseBlockBody(usize owner, usize open, UnitScope scope, usize depth) noexcept
    {
        const usize body = addUnit(open, owner, UnitScope::Statements);
        if (mHasFailed == true)
        {
            return mTokens.GetSize();
        }
        mResult.Units[body].IsBody = true;
        return parseBraces(body, open, scope, depth);
    }

    /// Note what the keyword at `index` says about the braces that follow it.
    void selectBodyScope(usize index, UnitScope& inoutScope) const noexcept
    {
        if (isWord(index, "enum") == true)
        {
            inoutScope = UnitScope::Enumerators;
        }
        else if (isWord(index, "struct") == true || isWord(index, "interface") == true ||
                 isWord(index, "extension") == true || isWord(index, "extern") == true ||
                 isWord(index, "namespace") == true || isWord(index, "cbuffer") == true ||
                 (isWord(index, "class") == true && inoutScope != UnitScope::Enumerators))
        {
            inoutScope = UnitScope::Declarations;
        }
    }

    /// Parse a unit that a `;`, its own braces or, among enumerators, a `,` ends.
    [[nodiscard]] usize parsePlain(usize unit, usize index, UnitScope scope, usize depth) noexcept
    {
        StaticArray<Punctuator, MAX_SYNTAX_DEPTH> open{};
        usize openCount = 0;
        usize openBraceCount = 0;
        UnitScope bodyScope = UnitScope::Statements;
        while (index < mTokens.GetSize())
        {
            if (isDirective(index) == true || mTokens[index].Kind != TokenKind::Punctuator)
            {
                if (openCount == 0 && isDirective(index) == false)
                {
                    selectBodyScope(index, bodyScope);
                }
                ++index;
                continue;
            }
            const Punctuator symbol = mTokens[index].Symbol;
            if (isBlockOpen(index) == true && openCount == 0)
            {
                const usize end = parseBlockBody(unit, index, bodyScope, depth);
                if (mHasFailed == true)
                {
                    return mTokens.GetSize();
                }
                const bool isTerminated = isPunctuator(end, Punctuator::Semicolon) == true;
                close(unit, isTerminated == true ? end : end - 1, true);
                return isTerminated == true ? end + 1 : end;
            }
            if (isOpening(symbol) == true && openCount < open.GetSize())
            {
                open[openCount] = symbol;
                ++openCount;
                openBraceCount += symbol == Punctuator::LeftBrace ? 1 : 0;
            }
            else if (symbol == Punctuator::RightBrace && openBraceCount == 0)
            {
                // The `}` belongs to the enclosing block. The last enumerator needs no terminator.
                close(unit, index - 1, scope == UnitScope::Enumerators && openCount == 0);
                return index;
            }
            else if (isClosing(symbol) == true)
            {
                if (openCount == 0)
                {
                    mResult.Units[unit].IsComplete = false;
                }
                else
                {
                    --openCount;
                    openBraceCount -= open[openCount] == Punctuator::LeftBrace ? 1 : 0;
                    if (arePaired(open[openCount], symbol) == false)
                    {
                        mResult.Units[unit].IsComplete = false;
                    }
                }
            }
            else if (openCount == 0 && (symbol == Punctuator::Semicolon ||
                                        (symbol == Punctuator::Comma && scope == UnitScope::Enumerators)))
            {
                close(unit, index, true);
                return index + 1;
            }
            ++index;
        }
        close(unit, index - 1, false);
        return index;
    }

    [[nodiscard]] static bool arePaired(Punctuator open, Punctuator closing) noexcept
    {
        return (open == Punctuator::LeftParenthesis && closing == Punctuator::RightParenthesis) ||
               (open == Punctuator::LeftBracket && closing == Punctuator::RightBracket) ||
               (open == Punctuator::LeftBrace && closing == Punctuator::RightBrace);
    }

    /// Pass incompleteness up to the enclosing units and record each token's innermost unit.
    [[nodiscard]] bool finish() noexcept
    {
        Array<FormatUnit>& units = mResult.Units;
        for (usize end = units.GetSize(); end > 0; --end)
        {
            const FormatUnit& unit = units[end - 1];
            if (unit.IsComplete == false && unit.Parent != NO_FORMAT_UNIT)
            {
                units[unit.Parent].IsComplete = false;
            }
        }
        if (mResult.Leaves.TryResize(mTokens.GetSize(), NO_FORMAT_UNIT) == false)
        {
            return false;
        }
        usize current = NO_FORMAT_UNIT;
        usize next = 0;
        for (usize token = 0; token < mTokens.GetSize(); ++token)
        {
            while (current != NO_FORMAT_UNIT && units[current].Last < token)
            {
                current = units[current].Parent;
            }
            while (next < units.GetSize() && units[next].First == token)
            {
                current = next;
                ++next;
            }
            mResult.Leaves[token] = current;
        }
        return true;
    }

    std::string_view mText;
    const Array<Token>& mTokens;
    const Array<LayoutCell>& mCells;
    FormatUnits& mResult;
    bool mHasFailed = false;
};
// NOLINTEND(bugprone-easily-swappable-parameters)
} // namespace

bool BuildFormatUnits(std::string_view text,
                      const Array<Token>& tokens,
                      const Array<LayoutCell>& cells,
                      FormatUnits& outUnits) noexcept
{
    UnitBuilder builder(text, tokens, cells, outUnits);
    return builder.Run();
}
} // namespace ludus::tooling::shader_language::internal
