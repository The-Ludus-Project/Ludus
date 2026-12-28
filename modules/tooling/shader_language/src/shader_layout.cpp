#include "internal/call_layout.hpp"

#include <ludus/tooling/shader_language/limits.hpp>

#include "internal/keywords.hpp"
#include "internal/operators.hpp"
#include "internal/type_table.hpp"

namespace ludus::tooling::shader_language::internal
{
namespace
{
using namespace foundation;

struct Placement final
{
    usize Column;
    usize Anchor;
    usize Suffix;
};

struct Row final
{
    usize First = 0;
    usize Type = 0;
    usize Name = 0;
    usize Operator = 0;
    usize End = 0;
};

// Widths include the separator before the following column. A missing qualifier occupies
// no space in the unpadded row. Padding never participates in the initial wrap decision.
struct Columns final
{
    usize Qualifier = 0;
    usize Type = 0;
    usize Name = 0;
};

[[nodiscard]] usize Wider(usize left, usize right) noexcept
{
    return left > right ? left : right;
}

class ShaderLayout final
{
public:
    ShaderLayout(std::string_view source,
                 const Array<Token>& tokens,
                 const CallStyle& style,
                 Array<LayoutCell>& inoutCells) noexcept
        : mSource(source), mTokens(tokens), mStyle(style), mCells(inoutCells)
    {
    }

    void Run() noexcept
    {
        prepareCalls();
        // Pairing stops at comments, directives and blank lines. Never join across a broken pair.
        usize first = 0;
        for (usize i = 0; i < mTokens.GetSize(); ++i)
        {
            LayoutCell& cell = mCells[i];
            if (cell.IsDirective == true || cell.IsBlock == true || mTokens[i].Kind == TokenKind::Comment)
            {
                first = i + 1;
                continue;
            }
            if (cell.IsBarrier == true)
            {
                first = i;
            }
            if (cell.Close > i)
            {
                const usize end = cell.Close + 1;
                if (cell.IsAttribute == true || cell.IsSignature == true)
                {
                    planList(first, i, end);
                    if (cell.IsAttribute == true && end < mCells.GetSize() && mCells[end].ShouldStartLine == false &&
                        mTokens[end].Kind != TokenKind::Comment && symbol(end) != Punctuator::Semicolon)
                    {
                        // Include a short leading attribute in the header's anchor. If the combined
                        // header cannot fit, move the declaration or loop to its own line.
                        usize stop = end;
                        while (stop < mCells.GetSize() && mCells[stop].IsBlock == false &&
                               mCells[stop].IsDirective == false && symbol(stop) != Punctuator::Semicolon &&
                               mTokens[stop].Kind != TokenKind::Comment && mCells[stop].IsAttribute == false)
                        {
                            stop = next(stop);
                        }
                        if (mCells[end].IsAttribute == true || mCells[first].Indent + width(first, stop) > mStyle.Limit)
                        {
                            wrap(mCells[end], mCells[first].Indent);
                            first = end;
                        }
                    }
                    else
                    {
                        first = end;
                    }
                }
                else if (i > first && (word(i - 1) == "if" || word(i - 1) == "while" || word(i - 1) == "for"))
                {
                    planControl(first, i, end);
                    first = end;
                }
                else if (symbol(i) == Punctuator::LeftBrace)
                {
                    planInitializer(i, {startColumn(first, i), mCells[first].Indent, 1}, 0);
                    first = end;
                }
                i = cell.Close;
            }
            else if (symbol(i) == Punctuator::Semicolon)
            {
                // A barrier inside an expression leaves only a suffix. Its first token has
                // no independent statement indent, even if it starts an authored line.
                if (first < i && mCells[first].IsStatementStart == true)
                {
                    planStatement(first, i);
                }
                first = i + 1;
            }
            else if (symbol(i) == Punctuator::LeftParenthesis || symbol(i) == Punctuator::LeftBracket ||
                     symbol(i) == Punctuator::RightParenthesis || symbol(i) == Punctuator::RightBracket ||
                     symbol(i) == Punctuator::LeftBrace || symbol(i) == Punctuator::RightBrace)
            {
                first = i + 1;
            }
        }
    }

private:
    [[nodiscard]] Punctuator symbol(usize i) const noexcept
    {
        return mTokens[i].Symbol;
    }

    [[nodiscard]] std::string_view word(usize i) const noexcept
    {
        return mSource.substr(mTokens[i].SpellingOffset, mTokens[i].SpellingSize);
    }

    [[nodiscard]] usize next(usize i) const noexcept
    {
        return mCells[i].Close > i ? mCells[i].Close + 1 : i + 1;
    }

    [[nodiscard]] usize offset(usize i) const noexcept
    {
        return (i == 0 ? 0 : mCells[i - 1].FlatEnd) + (mCells[i].HasSpace == true ? 1 : 0);
    }

    [[nodiscard]] usize width(usize first, usize end) const noexcept
    {
        return first >= end ? 0 : mCells[end - 1].FlatEnd - offset(first);
    }

    [[nodiscard]] usize startColumn(usize first, usize i) const noexcept
    {
        return mCells[first].Indent + offset(i) - offset(first);
    }

    [[nodiscard]] usize find(usize first, usize end, Punctuator target) const noexcept
    {
        for (usize i = first; i < end; i = next(i))
        {
            if (symbol(i) == target && mCells[i].IsGeneric == false)
            {
                return i;
            }
        }
        return end;
    }

    void flatten(usize first, usize end) noexcept
    {
        for (usize i = first; i < end; ++i)
        {
            mCells[i].IsPlanned = true;
            mCells[i].ShouldStartLine = false;
        }
    }

    static void wrap(LayoutCell& inoutCell, usize indent) noexcept
    {
        inoutCell.IsPlanned = true;
        inoutCell.ShouldStartLine = true;
        inoutCell.HasFixedIndent = true;
        inoutCell.Indent = indent;
    }

    // Recognize only a qualified type followed by a name. Array suffixes stay with the name.
    [[nodiscard]] Row readRow(usize first, usize end, bool isParameter) const noexcept
    {
        Row row{first, first, first, end, end};
        usize i = first;
        while (i < end && (word(i) == "const" || word(i) == "uniform" || word(i) == "static" ||
                           word(i) == "groupshared" || word(i) == "in" || word(i) == "out" || word(i) == "inout"))
        {
            ++i;
        }
        if (isParameter == true)
        {
            row.Type = i;
        }
        if (i >= end || mTokens[i].Kind != TokenKind::Identifier || IsKeyword(word(i)) == true)
        {
            return {};
        }
        ++i;
        while (i < end)
        {
            if (symbol(i) == Punctuator::ColonColon && i + 1 < end)
            {
                i += 2;
            }
            else if (symbol(i) == Punctuator::Less && mCells[i].Close > i)
            {
                i = next(i);
            }
            else
            {
                break;
            }
        }
        if (i < end && mTokens[i].Kind == TokenKind::Identifier)
        {
            row.Name = i++;
        }
        else if (isParameter == true)
        {
            return {};
        }
        while (i < end && (symbol(i) == Punctuator::LeftBracket || symbol(i) == Punctuator::Period))
        {
            i = symbol(i) == Punctuator::Period ? i + 2 : next(i);
        }
        if (i < end && (IsAssignmentOperator(symbol(i)) == true || symbol(i) == Punctuator::Colon))
        {
            row.Operator = i;
        }
        else if (i != end || row.Name == first)
        {
            return {};
        }
        return row;
    }

    [[nodiscard]] Columns measure(const Row& row) const noexcept
    {
        const usize leading = row.Operator < row.End && IsAssignmentOperator(symbol(row.Operator)) == true
                                  ? mTokens[row.Operator].SpellingSize - 1
                                  : 0;
        return {offset(row.Type) - offset(row.First),
                offset(row.Name) - offset(row.Type),
                row.Operator < row.End ? offset(row.Operator) - offset(row.Name) + leading : 0};
    }

    void includeRow(const Row& row, Columns& inoutColumns) const noexcept
    {
        const Columns sizes = measure(row);
        inoutColumns.Qualifier = Wider(inoutColumns.Qualifier, sizes.Qualifier);
        inoutColumns.Type = Wider(inoutColumns.Type, sizes.Type);
        inoutColumns.Name = Wider(inoutColumns.Name, sizes.Name);
    }

    void padRow(const Row& row, Columns columns) noexcept
    {
        const Columns sizes = measure(row);
        mCells[row.Type].Padding += columns.Qualifier - sizes.Qualifier;
        mCells[row.Name].Padding += columns.Type - sizes.Type;
        if (row.Operator < row.End)
        {
            mCells[row.Operator].Padding += columns.Name - sizes.Name;
        }
        mCells[row.Name].IsPlanned = true;
    }

    [[nodiscard]] Row statementRow(usize first) const noexcept
    {
        if (mCells[first].IsStatementStart == false || mCells[first].IsVerbatim == true)
        {
            return {};
        }
        usize end = first;
        while (end < mCells.GetSize() && mCells[end].IsBlock == false && mCells[end].IsDirective == false &&
               mTokens[end].Kind != TokenKind::Comment && (first == end || mCells[end].ShouldStartLine == false))
        {
            if (symbol(end) == Punctuator::Semicolon)
            {
                return readRow(first, end, false);
            }
            ++end;
        }
        return {};
    }

public:
    void PlanArgument(ArgumentRange argument) noexcept
    {
        usize first = argument.First;
        if (first + 1 < argument.End &&
            (symbol(first + 1) == Punctuator::Equal || symbol(first + 1) == Punctuator::EqualGreater ||
             symbol(first + 1) == Punctuator::LessEqualGreater))
        {
            first += 2;
        }
        if (first < argument.End)
        {
            const usize column = argument.Column + offset(first) - offset(argument.First);
            if (symbol(first) == Punctuator::LeftBrace && mCells[first].Close == argument.End - 1)
            {
                planInitializer(first, {column, argument.Column, argument.Suffix}, 0);
            }
            else
            {
                planExpression(first,
                               argument.End,
                               {column, argument.Column + mStyle.Continuation, argument.Suffix},
                               0);
            }
        }
    }

    void AlignStatements() noexcept
    {
        for (usize first = 0; first < mCells.GetSize();)
        {
            if (first != 0 && mCells[first].ShouldStartLine == false)
            {
                ++first;
                continue;
            }
            const Row head = statementRow(first);
            if (head.End == 0)
            {
                ++first;
                continue;
            }
            Columns columns;
            includeRow(head, columns);
            usize end = head.End + 1;
            while (end < mCells.GetSize() && mCells[end].ShouldStartLine == true && mCells[end].IsBarrier == false &&
                   mCells[end].Indent == mCells[first].Indent)
            {
                const Row row = statementRow(end);
                if (row.End == 0 || (row.Name == end) != (head.Name == first))
                {
                    break;
                }
                includeRow(row, columns);
                end = row.End + 1;
            }
            if (end != head.End + 1)
            {
                bool canPad = true;
                for (usize i = first; i < end;)
                {
                    const Row row = statementRow(i);
                    const Columns sizes = measure(row);
                    const usize padding =
                        columns.Type - sizes.Type + (row.Operator < row.End ? columns.Name - sizes.Name : 0);
                    if (mCells[i].Indent + width(i, row.End + 1) + padding > mStyle.Limit)
                    {
                        canPad = false;
                        break;
                    }
                    i = row.End + 1;
                }
                if (canPad == true)
                {
                    for (usize i = first; i < end;)
                    {
                        const Row row = statementRow(i);
                        padRow(row, columns);
                        i = row.End + 1;
                    }
                }
            }
            first = end;
        }
    }

private:
    void planList(usize first, usize open, usize end) noexcept
    {
        const usize close = end - 1;
        if (open + 1 == close)
        {
            return;
        }
        const bool isSignature = mCells[open].IsSignature;
        const usize suffix = end < mCells.GetSize() && symbol(end) == Punctuator::Semicolon ? 1 : 0;
        const usize anchor = startColumn(first, open) + 1;
        const bool shouldWrap = anchor + width(open + 1, end) + suffix > mStyle.Limit;
        Columns columns;
        for (usize i = open + 1; i < close;)
        {
            const usize comma = find(i, close, Punctuator::Comma);
            if (comma == i)
            {
                return;
            }
            if (isSignature == true)
            {
                const Row row = readRow(i, comma, true);
                if (row.End == 0)
                {
                    return;
                }
                includeRow(row, columns);
            }
            i = comma + 1;
        }
        flatten(open + 1, end);
        if (shouldWrap == false)
        {
            return;
        }
        usize longest = 0;
        usize padded = 0;
        for (usize i = open + 1; i < close;)
        {
            const usize comma = find(i, close, Punctuator::Comma);
            const usize length = width(i, comma + 1) + (comma == close ? suffix : 0);
            longest = Wider(longest, length);
            if (isSignature == true)
            {
                const Columns sizes = measure(readRow(i, comma, true));
                padded = Wider(padded,
                               length + columns.Qualifier - sizes.Qualifier + columns.Type - sizes.Type +
                                   (sizes.Name == 0 ? 0 : columns.Name - sizes.Name));
            }
            i = comma + 1;
        }
        const usize fallback = mCells[first].Indent + mStyle.Continuation;
        const usize indent =
            (anchor > mStyle.MaxAlignment || anchor + longest > mStyle.Limit) && fallback < anchor ? fallback : anchor;
        for (usize i = open + 1; i < close;)
        {
            const usize comma = find(i, close, Punctuator::Comma);
            if (i != open + 1 || indent != anchor)
            {
                wrap(mCells[i], indent);
            }
            if (isSignature == true && indent + padded <= mStyle.Limit)
            {
                padRow(readRow(i, comma, true), columns);
            }
            i = comma + 1;
        }
    }

    void planControl(usize first, usize open, usize end) noexcept
    {
        const usize close = end - 1;
        const usize begin = open + 1;
        const usize anchor = startColumn(first, open) + 1;
        const bool isLoop = word(open - 1) == "for";
        const usize test = find(begin, close, Punctuator::Semicolon) + 1;
        const usize step = find(test, close, Punctuator::Semicolon) + 1;
        if (isLoop == true && (test > close || step > close))
        {
            return;
        }
        flatten(begin, end);
        if (anchor + width(begin, end) <= mStyle.Limit)
        {
            return;
        }
        if (isLoop == true)
        {
            wrap(mCells[test], anchor);
            if (step < close)
            {
                wrap(mCells[step], anchor);
            }
            planExpression(test, step - 1, {anchor, anchor + mStyle.Continuation, 1}, 0);
            return;
        }
        // Reserve the leading operator column even for the first operand.
        constexpr usize OPERATOR_WIDTH = std::string_view("&& ").size();
        bool hasSplit = false;
        usize operand = begin;
        for (usize i = begin; i < close; i = next(i))
        {
            if (symbol(i) == Punctuator::AmpersandAmpersand || symbol(i) == Punctuator::PipePipe)
            {
                hasSplit = true;
                planExpression(operand, i, {anchor + OPERATOR_WIDTH, anchor + mStyle.Continuation, 0}, 0);
                wrap(mCells[i], anchor);
                operand = i + 1;
            }
        }
        if (hasSplit == true)
        {
            mCells[begin].Padding = OPERATOR_WIDTH;
            planExpression(operand, close, {anchor + OPERATOR_WIDTH, anchor + mStyle.Continuation, 1}, 0);
        }
        else if (begin < close)
        {
            // A call with a short comparison suffix can usually pack its arguments and keep
            // the comparison on its last line (the directional SampleKnife form).
            for (usize i = begin; i < close; i = next(i))
            {
                if (mCells[i].IsCall == true)
                {
                    return;
                }
            }
            planExpression(begin, close, {anchor, anchor, 1}, 0);
        }
    }

    void planInitializer(usize open, Placement position, usize depth) noexcept
    {
        const usize indent = position.Anchor;
        const usize close = mCells[open].Close;
        if (depth >= MAX_SYNTAX_DEPTH || close <= open + 1)
        {
            return;
        }
        bool isMultiline = position.Column + width(open, close + 1) + position.Suffix > mStyle.Limit;
        for (usize i = open + 1; i < close;)
        {
            if (symbol(i) != Punctuator::Period || i + 2 >= close || symbol(i + 2) != Punctuator::Equal)
            {
                return; // A positional list is not a LUSL initializer.
            }
            i = find(i, close, Punctuator::Comma) + 1;
        }
        for (usize i = open + 1; i <= close; ++i)
        {
            isMultiline = isMultiline == true || mCells[i].ShouldStartLine == true || mCells[i].HasGrid == true;
        }
        if (isMultiline == false)
        {
            return;
        }
        if (open != 0 && symbol(open - 1) == Punctuator::Equal)
        {
            wrap(mCells[open], indent);
        }
        wrap(mCells[close], indent);
        const usize memberIndent = indent + mStyle.Continuation;
        for (usize i = open + 1; i < close;)
        {
            wrap(mCells[i], memberIndent);
            const usize comma = find(i, close, Punctuator::Comma);
            constexpr usize DESIGNATOR_TOKENS = 3; // Period, member, equals.
            const usize value = i + DESIGNATOR_TOKENS;
            if (value < comma && symbol(value) == Punctuator::LeftBrace)
            {
                planInitializer(value, {startColumn(i, value), memberIndent, 1}, depth + 1);
            }
            else if (value < comma)
            {
                planExpression(value, comma, {startColumn(i, value), startColumn(i, value - 1), 1}, depth + 1);
            }
            i = comma + 1;
        }
    }

    void planStatement(usize first, usize end) noexcept
    {
        for (usize i = first; i < end; i = next(i))
        {
            if (IsAssignmentOperator(symbol(i)) == true || (i == first && word(i) == "return"))
            {
                if (i + 1 < end)
                {
                    const usize column = startColumn(first, i + 1);
                    const usize continuation = mCells[first].Indent + mStyle.Continuation;
                    const usize anchor =
                        i == first || column > mStyle.MaxAlignment ? continuation : startColumn(first, i);
                    planExpression(i + 1, end, {column, anchor, 1}, 0);
                }
                return;
            }
        }
        planExpression(first, end, {mCells[first].Indent, mCells[first].Indent + mStyle.Continuation, 1}, 0);
    }

    [[nodiscard]] uint32 precedence(usize i) const noexcept
    {
        return mCells[i].IsUnary == true || mCells[i].IsGeneric == true ? 0 : GetPrecedence(symbol(i));
    }

    void planExpression(usize first, usize end, Placement position, usize depth) noexcept
    {
        const usize column = position.Column;
        const usize anchor = position.Anchor;
        const usize suffix = position.Suffix;
        if (first >= end || depth >= MAX_SYNTAX_DEPTH || column + width(first, end) + suffix <= mStyle.Limit)
        {
            return;
        }
        uint32 lowest = 0;
        for (usize i = first; i < end; i = next(i))
        {
            if (symbol(i) == Punctuator::Question)
            {
                planConditional(first, end, position, depth);
                return;
            }
            const uint32 rank = precedence(i);
            if (rank != 0 && (lowest == 0 || rank < lowest))
            {
                lowest = rank;
            }
        }
        if (lowest == 0)
        {
            if (symbol(first) == Punctuator::LeftParenthesis && mCells[first].Close == end - 1)
            {
                flatten(first + 1, end);
                planExpression(first + 1, end - 1, {column + 1, column + 1, suffix + 1}, depth + 1);
            }
            else
            {
                planChain(first, end, position);
            }
            return;
        }
        flatten(first + 1, end);
        usize operand = first;
        usize start = column;
        for (usize i = first; i < end; i = next(i))
        {
            if (precedence(i) == lowest)
            {
                planExpression(operand, i, {start, anchor + mStyle.Continuation, 0}, depth + 1);
                wrap(mCells[i], anchor);
                start = anchor + width(i, i + 1) + 1;
                operand = i + 1;
            }
        }
        planExpression(operand, end, {start, anchor + mStyle.Continuation, suffix}, depth + 1);
    }

    [[nodiscard]] usize findColon(usize first, usize end) const noexcept
    {
        usize level = 0;
        for (usize i = first; i < end; i = next(i))
        {
            if (symbol(i) == Punctuator::Question)
            {
                ++level;
            }
            else if (symbol(i) == Punctuator::Colon)
            {
                if (level == 0)
                {
                    return i;
                }
                --level;
            }
        }
        return end;
    }

    // Walk the false arm iteratively. Only a nested true arm consumes another syntax level.
    void planConditional(usize first, usize end, Placement position, usize depth) noexcept
    {
        const usize column = position.Column;
        const usize anchor = position.Anchor;
        const usize suffix = position.Suffix;
        usize questionColumn = 0;
        usize longest = 0;
        usize count = 0;
        usize tail = first;
        while (tail < end)
        {
            const usize question = find(tail, end, Punctuator::Question);
            if (question == end)
            {
                break;
            }
            const usize colon = findColon(question + 1, end);
            if (question == tail || colon <= question + 1 || colon + 1 >= end)
            {
                return;
            }
            const usize start = tail == first ? column : anchor + 2;
            questionColumn = Wider(questionColumn, start + width(tail, question) + 1);
            longest = Wider(longest, width(question, colon));
            tail = colon + 1;
            ++count;
        }
        const bool canCascade = count > 1 && questionColumn <= mStyle.MaxAlignment &&
                                questionColumn + Wider(longest, 2 + width(tail, end) + suffix) <= mStyle.Limit;
        flatten(first + 1, end);
        for (usize i = first; i < tail;)
        {
            const usize question = find(i, end, Punctuator::Question);
            const usize colon = findColon(question + 1, end);
            if (canCascade == true)
            {
                const usize start = i == first ? column : anchor + 2;
                mCells[question].Padding = questionColumn - start - width(i, question) - 1;
                wrap(mCells[colon], colon + 1 == tail ? questionColumn : anchor);
            }
            else
            {
                wrap(mCells[question], anchor);
                wrap(mCells[colon], anchor);
                const usize nested = anchor + mStyle.Continuation;
                if (find(question + 1, colon, Punctuator::Question) < colon && depth + 1 < MAX_SYNTAX_DEPTH)
                {
                    planConditional(question + 1, colon, {anchor + 2, nested, 0}, depth + 1);
                }
                else
                {
                    planExpression(question + 1, colon, {anchor + 2, nested, 0}, depth + 1);
                }
            }
            i = colon + 1;
        }
        if (canCascade == false)
        {
            planExpression(tail, end, {anchor + 2, anchor + mStyle.Continuation, suffix}, depth + 1);
        }
    }

    [[nodiscard]] bool isSwizzle(usize i) const noexcept
    {
        const std::string_view name = word(i);
        return name.size() <= MAX_COMPONENTS && (name.find_first_not_of("xyzw") == std::string_view::npos ||
                                                 name.find_first_not_of("rgba") == std::string_view::npos);
    }

    void planChain(usize first, usize end, Placement position) noexcept
    {
        const usize column = position.Column;
        const usize suffix = position.Suffix;
        const usize dot = find(first, end, Punctuator::Period);
        if (dot == end)
        {
            return;
        }
        flatten(first + 1, end);
        const usize anchor = column + width(first, dot);
        usize start = dot;
        for (usize i = dot; i + 1 < end; i = next(i))
        {
            if (symbol(i) != Punctuator::Period)
            {
                continue;
            }
            const bool isMethod = i + 2 < end && mCells[i + 2].IsCall == true;
            if (isMethod == false && isSwizzle(i + 1) == true)
            {
                continue;
            }
            usize stop = find(i + 1, end, Punctuator::Period);
            while (stop + 1 < end && isSwizzle(stop + 1) == true)
            {
                stop = find(stop + 1, end, Punctuator::Period);
            }
            if (i > dot &&
                (isMethod == true || anchor + width(start, stop) + (stop == end ? suffix : 0) > mStyle.Limit))
            {
                wrap(mCells[i], anchor);
                start = i;
            }
        }
    }

    void prepareCalls() noexcept
    {
        usize lastGrid = mCells.GetSize();
        for (usize end = mCells.GetSize(); end > 0; --end)
        {
            const usize open = end - 1;
            LayoutCell& cell = mCells[open];
            if (cell.IsCall == false || cell.Close <= open + 1)
            {
                continue;
            }
            // Normalize a soft assignment break before measuring the suffix of an earlier
            // call on the same statement (for example a call inside an indexed destination).
            if (cell.Callee > 0 && symbol(cell.Callee - 1) == Punctuator::Equal &&
                mCells[cell.Callee - 1].IsDirective == false && mCells[cell.Callee].IsBarrier == false)
            {
                mCells[cell.Callee].ShouldStartLine = false;
            }
            cell.HasGrid = lastGrid < cell.Close;
            const SemanticType shape = ReadBuiltinShape(word(cell.Callee));
            if (shape.Kind != TypeKind::Matrix)
            {
                continue;
            }
            usize count = 0;
            for (usize i = open + 1; i < cell.Close;)
            {
                const usize comma = find(i, cell.Close, Punctuator::Comma);
                if (comma == i || symbol(i) == Punctuator::LeftBrace)
                {
                    break;
                }
                ++count;
                i = comma + 1;
            }
            if (count == static_cast<usize>(shape.Rows) * shape.Columns && symbol(cell.Close - 1) != Punctuator::Comma)
            {
                cell.GridColumns = shape.Columns;
                cell.HasGrid = true;
                lastGrid = open;
            }
        }
    }

    std::string_view mSource;
    const Array<Token>& mTokens;
    const CallStyle& mStyle;
    Array<LayoutCell>& mCells;
};
} // namespace

void PlanShaderLayout(std::string_view source,
                      const Array<Token>& tokens,
                      const CallStyle& style,
                      Array<LayoutCell>& inoutCells) noexcept
{
    ShaderLayout(source, tokens, style, inoutCells).Run();
}

void PlanArgument(std::string_view source,
                  const Array<Token>& tokens,
                  const CallStyle& style,
                  Array<LayoutCell>& inoutCells,
                  ArgumentRange argument) noexcept
{
    ShaderLayout(source, tokens, style, inoutCells).PlanArgument(argument);
}

void AlignShaderStatements(std::string_view source,
                           const Array<Token>& tokens,
                           const CallStyle& style,
                           Array<LayoutCell>& inoutCells) noexcept
{
    ShaderLayout(source, tokens, style, inoutCells).AlignStatements();
}
} // namespace ludus::tooling::shader_language::internal
