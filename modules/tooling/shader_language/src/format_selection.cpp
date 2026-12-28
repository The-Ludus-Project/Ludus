#include "internal/format_selection.hpp"

#include <ludus/foundation/base/core.h>

#include "internal/format_units.hpp"

namespace ludus::tooling::shader_language
{
std::string_view DescribeFormatRefusal(FormatRefusalReason reason) noexcept
{
    switch (reason)
    {
        case FormatRefusalReason::None:
            return {};
        case FormatRefusalReason::NoTarget:
            return "There is no statement here. Put the caret in a statement or select complete statements.";
        case FormatRefusalReason::CrossesUnit:
            return "The selection cuts through a statement. Expand it to the whole statement or select the enclosing "
                   "declaration.";
        case FormatRefusalReason::IndentationOutside:
            return "The first line's indentation is outside the selection but has to change with the lines below it. "
                   "Expand the selection to the whole statement.";
        case FormatRefusalReason::IncompleteUnit:
            return "This code is incomplete, or its #if branches repeat a bracket. Close its brackets, add the missing "
                   "';' or format the whole document.";
    }
    return {};
}
} // namespace ludus::tooling::shader_language

namespace ludus::tooling::shader_language::internal
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::uint8;
using foundation::usize;

/// Which part of a gap changes. A gap without a line break only changes as a whole.
enum class GapPart : uint8
{
    None = 0,
    Head = 1,  ///< Blanks that end the preceding line.
    Tail = 2,  ///< Indentation of the following line.
    Whole = 4, ///< Line breaks and blank lines too.
};

/// Parts of one gap that several targets asked for.
struct GapParts final
{
    uint8 Bits = 0;

    void Add(GapPart part) noexcept
    {
        Bits |= static_cast<uint8>(part);
    }

    [[nodiscard]] bool Has(GapPart part) const noexcept
    {
        return (Bits & static_cast<uint8>(part)) != 0;
    }
};

/// Tokens that one selection asks to format.
struct Target final
{
    usize First = 0;
    usize Last = 0;
};

[[nodiscard]] usize GetEnd(const FormatSpan& span) noexcept
{
    return span.Offset + span.Size;
}

[[nodiscard]] usize GetEnd(const Token& token) noexcept
{
    return usize{token.SpellingOffset} + token.SpellingSize;
}

[[nodiscard]] FormatSpan MakeSpan(usize begin, usize end) noexcept
{
    return FormatSpan{begin, end - begin};
}

[[nodiscard]] FormatSpan GetGap(std::string_view text, const Array<Token>& tokens, usize index) noexcept
{
    return MakeSpan(index == 0 ? 0 : GetEnd(tokens[index - 1]),
                    index == tokens.GetSize() ? text.size() : tokens[index].SpellingOffset);
}

[[nodiscard]] bool IsEmpty(const GapEdit& edit) noexcept
{
    return edit.Original.Size == 0 && edit.Printed.Size == 0;
}

[[nodiscard]] bool IsInside(const FormatSpan& part, const FormatSpan& whole) noexcept
{
    return part.Offset >= whole.Offset && GetEnd(part) <= GetEnd(whole);
}

/// True when `position` lies between the two bytes of a CRLF pair.
[[nodiscard]] bool IsInsideCrLf(std::string_view text, usize position) noexcept
{
    return position > 0 && position < text.size() && text[position - 1] == '\r' && text[position] == '\n';
}

/// Resolves selections to tokens and collects the gaps to change.
class SelectionPublisher final
{
public:
    SelectionPublisher(const PrintedSource& source, FormatRefusal& outRefusal, FormatResult& inoutResult) noexcept
        : mSource(source), mTokens(source.OriginalTokens), mRefusal(outRefusal), mResult(inoutResult)
    {
    }

    [[nodiscard]] bool Run(BorrowedView<const FormatSpan> selections) noexcept
    {
        mRefusal = FormatRefusal{};
        mResult.Text.Clear();
        mResult.Edits.Clear();
        if (BuildFormatUnits(mSource.Original, mTokens, mSource.Cells, mUnits) == false ||
            mGaps.TryResize(mTokens.GetSize() + 1, GapParts{}) == false)
        {
            return false;
        }
        bool hasTarget = false;
        for (usize index = 0; index < selections.GetSize() && mRefusal.Reason == FormatRefusalReason::None; ++index)
        {
            mRefusal.SelectionIndex = index;
            const FormatSpan& selection = selections[index];
            const bool isFound = selection.Size == 0 ? addCaret(selection.Offset) : addSelection(selection);
            hasTarget = hasTarget == true || isFound == true;
        }
        if (mRefusal.Reason == FormatRefusalReason::None)
        {
            mRefusal.SelectionIndex = 0;
            if (hasTarget == true)
            {
                return publish();
            }
            mRefusal.Reason = FormatRefusalReason::NoTarget;
        }
        return true;
    }

private:
    // ----- Gaps ----------------------------------------------------------------------------------

    /// The change that `parts` of gap `index` needs; empty when it is already canonical.
    [[nodiscard]] GapEdit getGapEdit(usize index, GapPart part) const noexcept
    {
        GapEdit edit;
        edit.Original = GetGap(mSource.Original, mTokens, index);
        edit.Printed = GetGap(mSource.Printed, mSource.PrintedTokens, index);
        if (part == GapPart::Head)
        {
            edit.Original.Size = findHeadSize(mSource.Original, edit.Original);
            edit.Printed.Size = findHeadSize(mSource.Printed, edit.Printed);
        }
        else if (part == GapPart::Tail)
        {
            edit.Original = findTail(mSource.Original, edit.Original);
            edit.Printed = findTail(mSource.Printed, edit.Printed);
        }
        return TrimGapEdit(mSource.Original, mSource.Printed, edit);
    }

    [[nodiscard]] static usize findHeadSize(std::string_view text, const FormatSpan& gap) noexcept
    {
        usize size = 0;
        while (size < gap.Size && text[gap.Offset + size] != '\n')
        {
            ++size;
        }
        return size < gap.Size && size > 0 && text[gap.Offset + size - 1] == '\r' ? size - 1 : size;
    }

    [[nodiscard]] static FormatSpan findTail(std::string_view text, const FormatSpan& gap) noexcept
    {
        usize begin = GetEnd(gap);
        while (begin > gap.Offset && text[begin - 1] != '\n')
        {
            --begin;
        }
        return MakeSpan(begin, GetEnd(gap));
    }

    [[nodiscard]] static bool hasLineBreak(std::string_view text, const FormatSpan& gap) noexcept
    {
        return text.substr(gap.Offset, gap.Size).find('\n') != std::string_view::npos;
    }

    /// Which part of the gap on one side of a target belongs to it. The other part, with its line
    /// breaks, belongs to the space between statements. Zero when the target owns nothing there.
    [[nodiscard]] GapPart getOwnedPart(usize index, GapPart part) const noexcept
    {
        const bool isBroken = hasLineBreak(mSource.Original, GetGap(mSource.Original, mTokens, index));
        const bool isCanonicalBroken =
            hasLineBreak(mSource.Printed, GetGap(mSource.Printed, mSource.PrintedTokens, index));
        if (index == mTokens.GetSize())
        {
            return isBroken == true ? part : GapPart::None;
        }
        if (index == 0)
        {
            return isBroken == true ? part : GapPart::Whole;
        }
        if (isCanonicalBroken == false)
        {
            return GapPart::None;
        }
        return isBroken == true ? part : GapPart::Whole;
    }

    /// Bytes that a selection must contain before `part` of gap `index` can change: the changed bytes, or
    /// the whole gap where a statement moves to its own line. Empty when nothing changes.
    [[nodiscard]] FormatSpan getNeededSpan(usize index, GapPart part) const noexcept
    {
        if (part == GapPart::None)
        {
            return FormatSpan{};
        }
        const GapEdit edit = getGapEdit(index, part);
        if (IsEmpty(edit) == true)
        {
            return FormatSpan{};
        }
        return part == GapPart::Whole ? GetGap(mSource.Original, mTokens, index) : edit.Original;
    }

    /// Change every gap between the tokens of `target`.
    void addInterior(const Target& target) noexcept
    {
        for (usize index = target.First + 1; index <= target.Last; ++index)
        {
            mGaps[index].Add(GapPart::Whole);
        }
    }

    [[nodiscard]] bool isPrintedOnOneLine(const Target& target) const noexcept
    {
        for (usize index = target.First + 1; index <= target.Last; ++index)
        {
            if (hasLineBreak(mSource.Printed, GetGap(mSource.Printed, mSource.PrintedTokens, index)) == true)
            {
                return false;
            }
        }
        return true;
    }

    // ----- Units ---------------------------------------------------------------------------------

    [[nodiscard]] const FormatUnit& getUnit(usize index) const noexcept
    {
        return mUnits.Units[index];
    }

    [[nodiscard]] bool isAncestor(usize ancestor, usize unit) const noexcept
    {
        while (unit != NO_FORMAT_UNIT && unit > ancestor)
        {
            unit = getUnit(unit).Parent;
        }
        return unit == ancestor;
    }

    /// The unit a caret means: the construct that owns its braces, or the code beside a comment.
    [[nodiscard]] usize getCaretUnit(usize unit) const noexcept
    {
        while (unit != NO_FORMAT_UNIT)
        {
            if (getUnit(unit).IsBody == true)
            {
                unit = getUnit(unit).Parent;
            }
            else if (getUnit(unit).IsAttached == true)
            {
                unit = getPrevious(unit);
            }
            else if (getUnit(unit).IsLeading == true)
            {
                // A comment has no children, so the next unit is its sibling.
                ++unit;
            }
            else
            {
                break;
            }
        }
        return unit;
    }

    /// The sibling that ends right before `unit`.
    [[nodiscard]] usize getPrevious(usize unit) const noexcept
    {
        usize previous = mUnits.Leaves[getUnit(unit).First - 1];
        while (getUnit(previous).Parent != getUnit(unit).Parent)
        {
            previous = getUnit(previous).Parent;
        }
        return previous;
    }

    /// Tokens of `unit` with the comments beside it on its lines.
    [[nodiscard]] Target getTarget(usize unit) const noexcept
    {
        Target target;
        target.First = getUnit(unit).First;
        target.Last = getUnit(unit).Last;
        while (target.First > 0 && mUnits.Leaves[target.First - 1] != NO_FORMAT_UNIT &&
               getUnit(mUnits.Leaves[target.First - 1]).IsLeading == true)
        {
            --target.First;
        }
        while (target.Last + 1 < mTokens.GetSize())
        {
            const usize next = mUnits.Leaves[target.Last + 1];
            if (next == NO_FORMAT_UNIT || getUnit(next).IsAttached == false ||
                getUnit(next).Parent != getUnit(unit).Parent)
            {
                break;
            }
            target.Last = getUnit(next).Last;
        }
        return target;
    }

    /// End of a token without the carriage return that a `//` comment takes from its CRLF line break.
    [[nodiscard]] usize getVisibleEnd(usize index) const noexcept
    {
        const usize end = GetEnd(mTokens[index]);
        return mSource.Original[end - 1] == '\r' ? end - 1 : end;
    }

    /// First token whose visible end is after `offset`, or the token count.
    [[nodiscard]] usize findTokenAfter(usize offset) const noexcept
    {
        usize low = 0;
        usize high = mTokens.GetSize();
        while (low < high)
        {
            const usize middle = low + (high - low) / 2;
            if (getVisibleEnd(middle) <= offset)
            {
                low = middle + 1;
            }
            else
            {
                high = middle;
            }
        }
        return low;
    }

    // ----- Carets --------------------------------------------------------------------------------

    /// The deeper of two units when one encloses the other, otherwise `fallback`.
    [[nodiscard]] usize pickInner(usize left, usize right, usize fallback) const noexcept
    {
        if (isAncestor(left, right) == true)
        {
            return right;
        }
        return isAncestor(right, left) == true ? left : fallback;
    }

    /// Innermost unit at a caret, or NO_FORMAT_UNIT between statements.
    [[nodiscard]] usize findCaretUnit(usize offset) const noexcept
    {
        const usize next = findTokenAfter(offset);
        const usize nextUnit = next < mTokens.GetSize() ? mUnits.Leaves[next] : NO_FORMAT_UNIT;
        const usize previousUnit = next > 0 ? mUnits.Leaves[next - 1] : NO_FORMAT_UNIT;
        if (next < mTokens.GetSize() && mTokens[next].SpellingOffset < offset)
        {
            return nextUnit;
        }
        FormatSpan gap = GetGap(mSource.Original, mTokens, next);
        if (next > 0)
        {
            gap = MakeSpan(getVisibleEnd(next - 1), GetEnd(gap));
        }
        const bool isOnNextLine = hasLineBreak(mSource.Original, MakeSpan(offset, GetEnd(gap))) == false;
        const bool isOnPreviousLine = hasLineBreak(mSource.Original, MakeSpan(gap.Offset, offset)) == false;
        const bool hasNext = nextUnit != NO_FORMAT_UNIT && isOnNextLine == true;
        const bool hasPrevious = previousUnit != NO_FORMAT_UNIT && isOnPreviousLine == true;
        if (hasNext == true && hasPrevious == true)
        {
            const bool isTouchingNext = offset == GetEnd(gap);
            const bool isTouchingPrevious = offset == gap.Offset;
            if (isTouchingNext != isTouchingPrevious)
            {
                return isTouchingNext == true ? nextUnit : previousUnit;
            }
            // Between two touching statements the caret means the one after it. In a wider gap it means neither.
            return pickInner(previousUnit, nextUnit, isTouchingNext == true ? nextUnit : NO_FORMAT_UNIT);
        }
        if (hasNext == true)
        {
            return nextUnit;
        }
        if (hasPrevious == true)
        {
            return previousUnit;
        }
        // A blank line inside a statement still belongs to it; one between statements does not.
        const bool isInsideUnit =
            nextUnit != NO_FORMAT_UNIT && nextUnit == previousUnit && mSource.Cells[next - 1].IsBlockOpen == false &&
            (mTokens[next].Kind != TokenKind::Punctuator || mTokens[next].Symbol != Punctuator::RightBrace);
        return isInsideUnit == true ? nextUnit : NO_FORMAT_UNIT;
    }

    [[nodiscard]] bool addCaret(usize offset) noexcept
    {
        const usize unit = getCaretUnit(findCaretUnit(offset));
        if (unit == NO_FORMAT_UNIT)
        {
            return false;
        }
        const Target target = getTarget(unit);
        if (getUnit(unit).IsComplete == false)
        {
            refuseIncomplete(target);
            return false;
        }
        addInterior(target);
        mGaps[target.First].Add(getOwnedPart(target.First, GapPart::Tail));
        mGaps[target.Last + 1].Add(getOwnedPart(target.Last + 1, GapPart::Head));
        return true;
    }

    // ----- Selections ----------------------------------------------------------------------------

    void refuseIncomplete(const Target& target) noexcept
    {
        mRefusal.Reason = FormatRefusalReason::IncompleteUnit;
        mRefusal.Statement = MakeSpan(mTokens[target.First].SpellingOffset, getVisibleEnd(target.Last));
    }

    /// The bytes to select so that formatting them also places their first and last line.
    [[nodiscard]] FormatSpan getExtent(const Target& target) const noexcept
    {
        const usize begin = mTokens[target.First].SpellingOffset;
        const usize end = getVisibleEnd(target.Last);
        const FormatSpan leading = getNeededSpan(target.First, getOwnedPart(target.First, GapPart::Tail));
        const FormatSpan trailing = getNeededSpan(target.Last + 1, getOwnedPart(target.Last + 1, GapPart::Head));
        return MakeSpan(leading.Size == 0 ? begin : leading.Offset, trailing.Size == 0 ? end : GetEnd(trailing));
    }

    /// Name the smallest statements that cover the tokens, and the declaration around them.
    void refuseCrossing(const Target& touched, FormatRefusalReason reason) noexcept
    {
        usize left = mUnits.Leaves[touched.First];
        usize right = mUnits.Leaves[touched.Last];
        usize common = left;
        while (common != NO_FORMAT_UNIT && isAncestor(common, right) == false)
        {
            common = getUnit(common).Parent;
        }
        Target target = touched;
        usize owner = common;
        // Prefer whole children over the unit around them when they cover everything between them.
        if (left != common && right != common)
        {
            while (getUnit(left).Parent != common)
            {
                left = getUnit(left).Parent;
            }
            while (getUnit(right).Parent != common)
            {
                right = getUnit(right).Parent;
            }
            target.First = getUnit(left).First;
            target.Last = getUnit(right).Last;
            if (isCovered(target) == false)
            {
                owner = getCaretUnit(common);
                target = Target{getUnit(owner).First, getUnit(owner).Last};
            }
        }
        else
        {
            // A cut comment is shown with the code beside it.
            owner = getCaretUnit(common);
            target = getUnit(common).IsAttached == true || getUnit(common).IsLeading == true
                         ? getTarget(owner)
                         : Target{getUnit(owner).First, getUnit(owner).Last};
        }
        if (isComplete(target) == false)
        {
            refuseIncomplete(target);
            return;
        }
        mRefusal.Reason = reason;
        mRefusal.Statement = getExtent(target);
        while (owner != NO_FORMAT_UNIT &&
               (getUnit(owner).IsDeclaration == false ||
                (getUnit(owner).First >= target.First && getUnit(owner).Last <= target.Last)))
        {
            owner = getUnit(owner).Parent;
        }
        if (owner != NO_FORMAT_UNIT && getUnit(owner).IsComplete == true)
        {
            mRefusal.Declaration = getExtent(Target{getUnit(owner).First, getUnit(owner).Last});
        }
    }

    /// The outermost unit around `token` that lies within `range`, or NO_FORMAT_UNIT.
    [[nodiscard]] usize findCovering(usize token, const Target& range) const noexcept
    {
        usize covering = NO_FORMAT_UNIT;
        usize unit = mUnits.Leaves[token];
        while (unit != NO_FORMAT_UNIT && getUnit(unit).First >= range.First && getUnit(unit).Last <= range.Last)
        {
            covering = unit;
            unit = getUnit(unit).Parent;
        }
        return covering;
    }

    /// True when whole units account for every token of `range`.
    [[nodiscard]] bool isCovered(const Target& range) const noexcept
    {
        usize token = range.First;
        while (token <= range.Last)
        {
            const usize unit = findCovering(token, range);
            if (unit == NO_FORMAT_UNIT)
            {
                return false;
            }
            token = getUnit(unit).Last + 1;
        }
        return true;
    }

    /// True when no unit of a covered `range` is unfinished.
    [[nodiscard]] bool isComplete(const Target& range) const noexcept
    {
        usize token = range.First;
        while (token <= range.Last)
        {
            const usize unit = findCovering(token, range);
            if (unit == NO_FORMAT_UNIT || getUnit(unit).IsComplete == false)
            {
                return false;
            }
            token = getUnit(unit).Last + 1;
        }
        return true;
    }

    [[nodiscard]] bool addSelection(const FormatSpan& selection) noexcept
    {
        const usize end = GetEnd(selection);
        Target target;
        target.First = findTokenAfter(selection.Offset);
        if (target.First == mTokens.GetSize() || mTokens[target.First].SpellingOffset >= end)
        {
            return false;
        }
        const usize after = findTokenAfter(end);
        target.Last = after < mTokens.GetSize() && mTokens[after].SpellingOffset < end ? after : after - 1;
        const bool isCut = mTokens[target.First].SpellingOffset < selection.Offset || getVisibleEnd(target.Last) > end;
        if (isCut == true || isCovered(target) == false)
        {
            refuseCrossing(target, FormatRefusalReason::CrossesUnit);
            return false;
        }
        if (isComplete(target) == false)
        {
            refuseIncomplete(target);
            return false;
        }
        const GapPart leading = getOwnedPart(target.First, GapPart::Tail);
        const GapPart trailing = getOwnedPart(target.Last + 1, GapPart::Head);
        if (leading != GapPart::None && isEditable(target.First, leading, selection) == false &&
            isPrintedOnOneLine(target) == false)
        {
            refuseCrossing(target, FormatRefusalReason::IndentationOutside);
            return false;
        }
        addInterior(target);
        addEdge(target.First, leading, selection);
        addEdge(target.Last + 1, trailing, selection);
        return true;
    }

    [[nodiscard]] bool isEditable(usize index, GapPart part, const FormatSpan& selection) const noexcept
    {
        const GapEdit edit = getGapEdit(index, part);
        return IsEmpty(edit) == true || IsInside(getNeededSpan(index, part), selection) == true;
    }

    /// Change as much of a gap at the edge of a selection as lies inside it.
    void addEdge(usize index, GapPart owned, const FormatSpan& selection) noexcept
    {
        if (IsInside(GetGap(mSource.Original, mTokens, index), selection) == true)
        {
            mGaps[index].Add(GapPart::Whole);
        }
        else if (owned != GapPart::None && isEditable(index, owned, selection) == true)
        {
            mGaps[index].Add(owned);
        }
    }

    // ----- Output --------------------------------------------------------------------------------

    [[nodiscard]] bool appendText(std::string_view text) noexcept
    {
        return mResult.Text.TryAddRange(BorrowedView<const char>(text.data(), text.size()));
    }

    [[nodiscard]] bool appendEdit(usize index, GapPart part, usize& inoutCopied) noexcept
    {
        const GapEdit edit = getGapEdit(index, part);
        if (IsEmpty(edit) == true)
        {
            return true;
        }
        if (appendText(mSource.Original.substr(inoutCopied, edit.Original.Offset - inoutCopied)) == false)
        {
            return false;
        }
        const usize replacement = mResult.Text.GetSize();
        inoutCopied = GetEnd(edit.Original);
        return appendText(mSource.Printed.substr(edit.Printed.Offset, edit.Printed.Size)) == true &&
               mResult.Edits.TryAdd(FormatEdit{edit.Original, replacement, edit.Printed.Size}) == true;
    }

    [[nodiscard]] bool publish() noexcept
    {
        usize copied = 0;
        for (usize index = 0; index < mGaps.GetSize(); ++index)
        {
            const GapParts parts = mGaps[index];
            if (parts.Has(GapPart::Whole) == true)
            {
                if (appendEdit(index, GapPart::Whole, copied) == false)
                {
                    return false;
                }
                continue;
            }
            if ((parts.Has(GapPart::Head) == true && appendEdit(index, GapPart::Head, copied) == false) ||
                (parts.Has(GapPart::Tail) == true && appendEdit(index, GapPart::Tail, copied) == false))
            {
                return false;
            }
        }
        return appendText(mSource.Original.substr(copied));
    }

    const PrintedSource& mSource;
    const Array<Token>& mTokens;
    FormatRefusal& mRefusal;
    FormatResult& mResult;
    FormatUnits mUnits;
    /// Per gap, which of its parts change.
    Array<GapParts> mGaps;
};
} // namespace

GapEdit TrimGapEdit(std::string_view original, std::string_view printed, const GapEdit& replacement) noexcept
{
    const std::string_view before = original.substr(replacement.Original.Offset, replacement.Original.Size);
    const std::string_view after = printed.substr(replacement.Printed.Offset, replacement.Printed.Size);
    if (before == after)
    {
        return GapEdit{};
    }
    const usize shared = before.size() < after.size() ? before.size() : after.size();
    usize prefix = 0;
    while (prefix < shared && before[prefix] == after[prefix])
    {
        ++prefix;
    }
    if (prefix > 0 && (IsInsideCrLf(before, prefix) == true || IsInsideCrLf(after, prefix) == true))
    {
        --prefix;
    }
    usize suffix = 0;
    while (suffix < shared - prefix && before[before.size() - suffix - 1] == after[after.size() - suffix - 1])
    {
        ++suffix;
    }
    if (suffix > 0 &&
        (IsInsideCrLf(before, before.size() - suffix) == true || IsInsideCrLf(after, after.size() - suffix) == true))
    {
        --suffix;
    }
    GapEdit trimmed;
    trimmed.Original = FormatSpan{replacement.Original.Offset + prefix, before.size() - prefix - suffix};
    trimmed.Printed = FormatSpan{replacement.Printed.Offset + prefix, after.size() - prefix - suffix};
    return trimmed;
}

bool PublishSelections(const PrintedSource& source,
                       BorrowedView<const FormatSpan> selections,
                       FormatRefusal& outRefusal,
                       FormatResult& inoutResult) noexcept
{
    SelectionPublisher publisher(source, outRefusal, inoutResult);
    return publisher.Run(selections);
}
} // namespace ludus::tooling::shader_language::internal
