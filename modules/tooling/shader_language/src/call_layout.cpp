#include "internal/call_layout.hpp"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/tooling/shader_language/limits.hpp>

namespace ludus::tooling::shader_language::internal
{
namespace
{
using namespace foundation;

// Fixed scalar widths for source layout, independent of terminal, font and UTF-16 offsets.
constexpr uint8 CONTINUATION_MASK = 0xc0;
constexpr uint8 CONTINUATION_PREFIX = 0x80;
constexpr uint8 PAYLOAD_MASK = 0x3f;
constexpr uint8 PAYLOAD_BITS = 6;
constexpr uint8 THREE_BYTE_PREFIX = 0xe0;
constexpr uint8 FOUR_BYTE_PREFIX = 0xf0;
constexpr uint8 TWO_BYTE_MASK = 0x1f;
constexpr uint8 THREE_BYTE_MASK = 0x0f;
constexpr uint8 FOUR_BYTE_MASK = 0x07;

[[nodiscard]] usize GetColumns(uint32 scalar) noexcept
{
    if ((scalar >= U'\u0300' && scalar <= U'\u036f') || (scalar >= U'\ufe00' && scalar <= U'\ufe0f') ||
        scalar == U'\u200d')
    {
        return 0;
    }
    const bool isWide = (scalar >= U'\u1100' && scalar <= U'\u115f') || (scalar >= U'\u2e80' && scalar <= U'\ua4cf') ||
                        (scalar >= U'\uac00' && scalar <= U'\ud7a3') || (scalar >= U'\uf900' && scalar <= U'\ufaff') ||
                        (scalar >= U'\uff01' && scalar <= U'\uff60') ||
                        (scalar >= U'\U0001f300' && scalar <= U'\U0001faff') ||
                        (scalar >= U'\U00020000' && scalar <= U'\U0003fffd');
    return isWide == true ? 2 : 1;
}

// Thanks to the Prettier contributors, Technical Details, Printing (https://prettier.io/docs/technical-details).
// Here the measured document is a token array. Prefix differences give flat widths without copying
// or reprinting subtrees. Each outer list admits at most two trials and one replay. Nested lists
// never branch the search, even when every argument is itself an oversized call.
struct Line final
{
    usize Column = 0;
    usize Indent = 0;
    usize AlignedTo = 0;
    usize Breaks = 0;
    usize Overflow = 0;

    void Finish(usize limit) noexcept
    {
        if (Column > limit)
        {
            Overflow += Column - limit;
        }
    }
};

class Planner final
{
public:
    Planner(const Array<Token>& tokens, const CallStyle& style, Array<LayoutCell>& inoutCells) noexcept
        : mTokens(tokens), mStyle(style), mCells(inoutCells)
    {
    }

    void Run() noexcept
    {
        pairLists();
        Line line;
        Line assignment;
        for (usize i = 0; i < mCells.GetSize(); ++i)
        {
            const LayoutCell& cell = mCells[i];
            if (cell.ShouldStartLine == true)
            {
                line.Indent = cell.Indent;
                line.AlignedTo = 0;
                line.Column = cell.Indent;
            }
            else if (cell.HasSpace == true)
            {
                ++line.Column;
            }
            line.Column += width(i, i + 1);
            if (mTokens[i].Symbol == Punctuator::Equal)
            {
                assignment = line;
            }
            if (cell.IsCall == true && cell.Close > i + 1)
            {
                choose(i, assignment, line);
                i = cell.Close;
            }
        }
        // Compute available padding from the chosen lines, including the closing punctuation.
        usize column = 0;
        usize start = 0;
        for (usize i = 0; i <= mCells.GetSize(); ++i)
        {
            if (i == mCells.GetSize() || mCells[i].ShouldStartLine == true)
            {
                for (usize j = start; j < i; ++j)
                {
                    mCells[j].Spare = column < mStyle.Limit ? mStyle.Limit - column : 0;
                }
                if (i == mCells.GetSize())
                {
                    break;
                }
                start = i;
                column = mCells[i].Indent;
            }
            column += width(i, i + 1) + (mCells[i].HasSpace == true && i != start ? 1 : 0);
        }
    }

private:
    void pairLists() noexcept
    {
        StaticArray<usize, MAX_SYNTAX_DEPTH> stack{};
        usize depth = 0;
        for (usize i = 0; i < mCells.GetSize(); ++i)
        {
            LayoutCell& cell = mCells[i];
            const Punctuator symbol = mTokens[i].Symbol;
            if (cell.IsDirective == true || cell.IsBarrier == true || symbol == Punctuator::Semicolon ||
                symbol == Punctuator::LeftBrace || symbol == Punctuator::RightBrace || symbol == Punctuator::Hash ||
                symbol == Punctuator::HashHash)
            {
                depth = 0;
                continue;
            }
            if (symbol == Punctuator::LeftParenthesis || symbol == Punctuator::LeftBracket)
            {
                if (depth == MAX_SYNTAX_DEPTH)
                {
                    return;
                }
                stack[depth++] = i;
            }
            else if (depth != 0 && (symbol == Punctuator::RightParenthesis || symbol == Punctuator::RightBracket))
            {
                const usize open = stack[--depth];
                if ((symbol == Punctuator::RightParenthesis) != (mTokens[open].Symbol == Punctuator::LeftParenthesis))
                {
                    depth = 0;
                    continue;
                }
                mCells[open].Close = i;
            }
        }
    }

    // Flat width of [first, end), excluding the gap before first.
    [[nodiscard]] usize width(usize first, usize end) const noexcept
    {
        if (first == end)
        {
            return 0;
        }
        const usize before = first == 0 ? 0 : mCells[first - 1].FlatEnd;
        return mCells[end - 1].FlatEnd - before - (mCells[first].HasSpace == true ? 1 : 0);
    }

    [[nodiscard]] usize nextArgument(usize first, usize close) const noexcept
    {
        for (usize i = first; i < close; ++i)
        {
            if (mTokens[i].Symbol == Punctuator::Comma && mCells[i].IsGeneric == false)
            {
                return i + 1;
            }
            if (mCells[i].Close > i)
            {
                i = mCells[i].Close;
            }
        }
        return close;
    }

    void wrap(usize index, usize indent, Line& inoutLine) noexcept
    {
        inoutLine.Finish(mStyle.Limit);
        ++inoutLine.Breaks;
        inoutLine.Column = indent;
        inoutLine.Indent = indent;
        mCells[index].ShouldStartLine = true;
        mCells[index].Indent = indent;
    }

    // A later argument can require a shallower anchor even when the first argument fits.
    [[nodiscard]] bool needsShallowerAnchor(usize open, const Line& line, usize suffix) const noexcept
    {
        const usize fallback = line.Indent + mStyle.Continuation;
        if (fallback >= line.Column)
        {
            return false;
        }
        if (line.Column > mStyle.MaxAlignment)
        {
            return true;
        }
        const usize close = mCells[open].Close;
        for (usize first = open + 1; first < close;)
        {
            const usize end = nextArgument(first, close);
            const usize required = width(first, end) + (end == close ? suffix + 1 : 0);
            if (line.Column + required > mStyle.Limit && (first == open + 1 || fallback + required <= mStyle.Limit))
            {
                return true;
            }
            first = end;
        }
        return false;
    }

    void pack(usize open, usize suffix, Line& inoutLine) noexcept
    {
        const usize close = mCells[open].Close;
        if (inoutLine.Column + width(open + 1, close + 1) + suffix <= mStyle.Limit)
        {
            inoutLine.Column += width(open + 1, close + 1);
            return;
        }
        const bool shouldIndent = needsShallowerAnchor(open, inoutLine, suffix);
        // A fallback is relative to the indent of the opener's line. That line can itself
        // depend on a padded ancestor, including through several nested fallback levels.
        const usize alignedTo = shouldIndent == true ? inoutLine.AlignedTo : open;
        const usize indent = shouldIndent == true ? inoutLine.Indent + mStyle.Continuation : inoutLine.Column;
        for (usize first = open + 1; first < close;)
        {
            const usize end = nextArgument(first, close);
            const usize tail = end == close ? suffix + 1 : 0;
            const usize flat = width(first, end);
            const bool isFirst = first == open + 1;
            const usize space = isFirst == true ? 0 : 1;
            const bool isTooLong = inoutLine.Column + space + flat + tail > mStyle.Limit;
            if ((isFirst == true && shouldIndent == true) || (isFirst == false && isTooLong == true))
            {
                wrap(first, indent, inoutLine);
                mCells[first].AlignedTo = alignedTo;
                inoutLine.AlignedTo = alignedTo;
            }
            else
            {
                inoutLine.Column += space;
            }
            if (inoutLine.Column + flat + tail <= mStyle.Limit)
            {
                inoutLine.Column += flat;
            }
            else
            {
                // Only split children after trying the complete argument on a fresh line.
                for (usize i = first; i < end; ++i)
                {
                    inoutLine.Column += width(i, i + 1) + (i != first && mCells[i].HasSpace == true ? 1 : 0);
                    const LayoutCell& child = mCells[i];
                    if (child.IsCall == true && child.Close > i + 1)
                    {
                        pack(i, tail + mCells[end - 1].FlatEnd - mCells[child.Close].FlatEnd, inoutLine);
                        i = child.Close;
                    }
                }
            }
            first = end;
        }
        ++inoutLine.Column;
    }

    [[nodiscard]] Line trial(usize open, usize suffix, Line line) noexcept
    {
        for (usize i = open + 1; i <= mCells[open].Close; ++i)
        {
            mCells[i].AlignedTo = 0;
            mCells[i].IsPlanned = true;
            mCells[i].ShouldStartLine = false;
        }
        line.Breaks = 0;
        line.Overflow = 0;
        pack(open, suffix, line);
        line.Column += suffix;
        line.Finish(mStyle.Limit);
        line.Column -= suffix;
        return line;
    }

    void choose(usize open, const Line& assignment, Line& inoutLine) noexcept
    {
        const usize close = mCells[open].Close;
        usize end = close + 1;
        while (end < mCells.GetSize() && mCells[end].ShouldStartLine == false && mCells[end].IsCall == false)
        {
            ++end;
        }
        // A following call may break after its opening parenthesis, never before it.
        if (end < mCells.GetSize() && mCells[end].ShouldStartLine == false)
        {
            ++end;
        }
        const usize suffix = mCells[end - 1].FlatEnd - mCells[close].FlatEnd;
        const usize callee = mCells[open].Callee;
        const bool hasAssignment = callee > 0 && mTokens[callee - 1].Symbol == Punctuator::Equal &&
                                   mCells[callee - 1].IsDirective == false && mCells[callee].IsBarrier == false;
        Line prefix = inoutLine;
        if (hasAssignment == true && mCells[callee].ShouldStartLine == true)
        {
            prefix.Column = assignment.Column + 1 + width(callee, open + 1);
            prefix.Indent = assignment.Indent;
        }
        Line best = trial(open, suffix, prefix);
        if (hasAssignment == true)
        {
            LayoutCell& name = mCells[callee];
            name.IsPlanned = true;
            name.ShouldStartLine = false;
            if (best.Breaks != 0 || best.Overflow != 0)
            {
                Line split;
                split.Indent = prefix.Indent + mStyle.Continuation;
                split.Column = split.Indent + width(callee, open + 1);
                Line other = trial(open, suffix, split);
                ++other.Breaks;
                if (other.Overflow < best.Overflow ||
                    (other.Overflow == best.Overflow &&
                     (other.Breaks < best.Breaks ||
                      (prefix.Column > mStyle.MaxAlignment && split.Column < prefix.Column))))
                {
                    name.ShouldStartLine = true;
                    name.Indent = split.Indent;
                    best = other;
                }
                else
                {
                    best = trial(open, suffix, prefix);
                }
            }
        }
        inoutLine = best;
    }

    const Array<Token>& mTokens;
    const CallStyle& mStyle;
    Array<LayoutCell>& mCells;
};
} // namespace

usize AdvanceColumn(std::string_view text, usize column, usize tab) noexcept
{
    for (usize i = 0; i < text.size(); ++i)
    {
        const uint8 first = static_cast<uint8>(text[i]);
        if (first == '\n')
        {
            column = 0;
        }
        else if (first == '\t')
        {
            column += tab - column % tab;
        }
        else if (first < CONTINUATION_PREFIX)
        {
            ++column;
        }
        else
        {
            const uint8 mask = first < THREE_BYTE_PREFIX  ? TWO_BYTE_MASK
                               : first < FOUR_BYTE_PREFIX ? THREE_BYTE_MASK
                                                          : FOUR_BYTE_MASK;
            uint32 scalar = first & mask;
            while (i + 1 < text.size() && (static_cast<uint8>(text[i + 1]) & CONTINUATION_MASK) == CONTINUATION_PREFIX)
            {
                scalar = (scalar << PAYLOAD_BITS) | (static_cast<uint8>(text[++i]) & PAYLOAD_MASK);
            }
            column += GetColumns(scalar);
        }
    }
    return column;
}

void PlanCalls(const Array<Token>& tokens, const CallStyle& style, Array<LayoutCell>& inoutCells) noexcept
{
    Planner(tokens, style, inoutCells).Run();
}
} // namespace ludus::tooling::shader_language::internal
