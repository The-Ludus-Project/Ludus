#include "internal/code_whitespace_map.h"

#include <ludus/foundation/base/core.h>

#include <QChar>

namespace ludus::editor
{
namespace
{
using namespace foundation;

[[nodiscard]] bool IsLayoutSpace(QChar character) noexcept
{
    return character == QLatin1Char(' ') || character == QLatin1Char('\n') || character == QLatin1Char('\t') ||
           character == QLatin1Char('\r') || character == QLatin1Char('\v') || character == QLatin1Char('\f');
}

[[nodiscard]] bool IsWordCharacter(QChar character)
{
    return character.isLetterOrNumber() == true || character == QLatin1Char('_') || character.isSurrogate() == true;
}

/// The end of the whitespace that starts at `position`.
[[nodiscard]] int32 SkipSpace(QStringView text, int32 position, int32 end) noexcept
{
    while (position < end && IsLayoutSpace(text.at(position)) == true)
    {
        ++position;
    }
    return position;
}

// The first prefix anchors a paragraph. Treat only its repetitions on consecutive lines, and the
// backslash that continues a line, as layout, keeping UTF-16 positions identical to those of the
// original text.
[[nodiscard]] QString MaskShaderLayout(QStringView text)
{
    QString masked = text.toString();
    isize previous = 0;
    for (isize start = 0; start < text.size();)
    {
        const isize newline = text.indexOf(QLatin1Char('\n'), start);
        const isize end = newline < 0 ? text.size() : newline;
        const QStringView line = text.sliced(start, end - start).trimmed();
        const isize length = line.startsWith(u"///") == true  ? QStringView(u"///").size()
                             : line.startsWith(u"//") == true ? QStringView(u"//").size()
                                                              : 0;
        if (length != 0 && length == previous)
        {
            const isize offset = line.data() - text.data();
            for (isize i = 0; i < length; ++i)
            {
                masked[offset + i] = QLatin1Char(' ');
            }
        }
        if (line.endsWith(u'\\') == true)
        {
            masked[line.data() - text.data() + line.size() - 1] = QLatin1Char(' ');
        }
        previous = length;
        start = end + 1;
    }
    return masked;
}
} // namespace

bool CodeWhitespaceMap::Make(QStringView before, QStringView after, CodeWhitespaceMap& outMap)
{
    const int32 beforeSize = static_cast<int32>(before.size());
    const int32 afterSize = static_cast<int32>(after.size());
    const int32 shared = qMin(beforeSize, afterSize);
    int32 prefix = 0;
    while (prefix < shared && before.at(prefix) == after.at(prefix))
    {
        ++prefix;
    }
    int32 suffix = 0;
    while (suffix < shared - prefix && before.at(beforeSize - suffix - 1) == after.at(afterSize - suffix - 1))
    {
        ++suffix;
    }
    // Take in the whole whitespace at both ends, so each run borders the tokens around it.
    while (prefix > 0 && IsLayoutSpace(before.at(prefix - 1)) == true)
    {
        --prefix;
    }
    while (suffix > 0 && IsLayoutSpace(before.at(beforeSize - suffix)) == true)
    {
        --suffix;
    }
    CodeWhitespaceMap map;
    map.mBefore = before;
    map.mAfter = after;
    const int32 beforeEnd = beforeSize - suffix;
    const int32 afterEnd = afterSize - suffix;
    int32 beforeAt = prefix;
    int32 afterAt = prefix;
    while (beforeAt < beforeEnd || afterAt < afterEnd)
    {
        const Run run
        {
            .BeforeStart = beforeAt,
            .BeforeEnd = SkipSpace(before, beforeAt, beforeEnd),
            .AfterStart = afterAt,
            .AfterEnd = SkipSpace(after, afterAt, afterEnd),
        };
        if (before.sliced(run.BeforeStart, run.BeforeEnd - run.BeforeStart) !=
            after.sliced(run.AfterStart, run.AfterEnd - run.AfterStart))
        {
            map.mRuns.append(run);
        }
        beforeAt = run.BeforeEnd;
        afterAt = run.AfterEnd;
        const bool hasBefore = beforeAt < beforeEnd;
        const bool hasAfter = afterAt < afterEnd;
        if (hasBefore != hasAfter || (hasBefore == true && before.at(beforeAt) != after.at(afterAt)))
        {
            return false;
        }
        if (hasBefore == true)
        {
            ++beforeAt;
            ++afterAt;
        }
    }
    outMap = Move(map);
    return true;
}

bool CodeWhitespaceMap::MakeForShader(QStringView before, QStringView after, CodeWhitespaceMap& outMap)
{
    if (Make(before, after, outMap) == true)
    {
        return true;
    }
    const QString maskedBefore = MaskShaderLayout(before);
    const QString maskedAfter = MaskShaderLayout(after);
    if (Make(maskedBefore, maskedAfter, outMap) == false)
    {
        return false;
    }
    // Use the actual prefixes for edit replay and borrow only the caller's views.
    outMap.mBefore = before;
    outMap.mAfter = after;
    return true;
}

bool CodeWhitespaceMap::IsIdentity() const noexcept
{
    return mRuns.isEmpty();
}

isize CodeWhitespaceMap::findRun(int32 position) const
{
    isize low = 0;
    isize high = mRuns.size();
    while (low < high)
    {
        const isize middle = low + (high - low) / 2;
        if (mRuns.at(middle).BeforeEnd < position)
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

int32 CodeWhitespaceMap::shift(int32 position, isize next) const
{
    if (next == 0)
    {
        return position;
    }
    const Run& previous = mRuns.at(next - 1);
    return position + previous.AfterEnd - previous.BeforeEnd;
}

bool CodeWhitespaceMap::isLineStart(int32 position, const Run& run) const
{
    return position > run.BeforeStart && mBefore.at(position - 1) == QLatin1Char('\n');
}

int32 CodeWhitespaceMap::mapLineStart(int32 position, const Run& run) const
{
    const QStringView before = mBefore.sliced(run.BeforeStart, run.BeforeEnd - run.BeforeStart);
    const QStringView after = mAfter.sliced(run.AfterStart, run.AfterEnd - run.AfterStart);
    const isize kept = after.count(QLatin1Char('\n'));
    if (kept == 0)
    {
        return run.AfterEnd;
    }
    const isize line = before.first(position - run.BeforeStart).count(QLatin1Char('\n'));
    // The token's own line stays its own line; blank lines keep their distance from the token before.
    const isize target = line == before.count(QLatin1Char('\n')) ? kept : qMin(line, kept);
    isize offset = 0;
    for (isize index = 0; index < target; ++index)
    {
        offset = after.indexOf(QLatin1Char('\n'), offset) + 1;
    }
    return run.AfterStart + static_cast<int32>(offset);
}

int32 CodeWhitespaceMap::mapInRun(int32 position, const Run& run) const
{
    if (run.BeforeStart == run.BeforeEnd)
    {
        const bool hasPrevious = position > 0;
        const bool hasNext = position < mBefore.size();
        if (hasPrevious == false || hasNext == false)
        {
            return hasNext == true ? run.AfterEnd : run.AfterStart;
        }
        const QChar previous = mBefore.at(position - 1);
        const QChar next = mBefore.at(position);
        const bool isBeforeClosing = next == QLatin1Char('}') && previous != QLatin1Char('{');
        const bool isAfterWord = IsWordCharacter(previous) == true && IsWordCharacter(next) == false;
        return isBeforeClosing == true || isAfterWord == true ? run.AfterStart : run.AfterEnd;
    }
    if (position == run.BeforeStart || position == run.BeforeEnd)
    {
        return position == run.BeforeStart ? run.AfterStart : run.AfterEnd;
    }
    if (isLineStart(position, run) == true)
    {
        return mapLineStart(position, run);
    }
    const QStringView leading = mBefore.sliced(run.BeforeStart, position - run.BeforeStart);
    const QStringView trailing = mBefore.sliced(position, run.BeforeEnd - position);
    if (trailing.contains(QLatin1Char('\n')) == false)
    {
        return run.AfterEnd;
    }
    if (leading.contains(QLatin1Char('\n')) == false)
    {
        return run.AfterStart;
    }
    const isize lineStart = leading.lastIndexOf(QLatin1Char('\n')) + 1;
    return mapLineStart(run.BeforeStart + static_cast<int32>(lineStart), run);
}

int32 CodeWhitespaceMap::MapCaret(int32 position) const
{
    const isize index = findRun(position);
    if (index == mRuns.size() || mRuns.at(index).BeforeStart > position)
    {
        return shift(position, index);
    }
    return mapInRun(position, mRuns.at(index));
}

CodeSecondaryCursor CodeWhitespaceMap::MapSelection(const CodeSecondaryCursor& selection) const
{
    const int32 low = selection.Start();
    const int32 high = selection.End();
    int32 mappedLow = MapCaret(low);
    int32 mappedHigh = MapCaret(high);
    const isize lowRun = findRun(low);
    const isize highRun = findRun(high);
    // Both ends in one run select whitespace alone, so neither has a selected token to follow.
    if (low != high && (lowRun != highRun || lowRun == mRuns.size() || mRuns.at(lowRun).BeforeStart > low))
    {
        if (lowRun < mRuns.size() && mRuns.at(lowRun).BeforeStart <= low)
        {
            const Run& run = mRuns.at(lowRun);
            const bool isKeptLine = low != run.BeforeEnd && isLineStart(low, run) == true;
            mappedLow = isKeptLine == true ? mapLineStart(low, run) : run.AfterEnd;
        }
        if (highRun < mRuns.size() && mRuns.at(highRun).BeforeStart <= high)
        {
            const Run& run = mRuns.at(highRun);
            mappedHigh = isLineStart(high, run) == true ? mapLineStart(high, run) : run.AfterStart;
        }
    }
    const bool isForward = selection.Anchor <= selection.Caret;
    return CodeSecondaryCursor
    {
        .Anchor = isForward == true ? mappedLow : mappedHigh,
        .Caret = isForward == true ? mappedHigh : mappedLow,
    };
}

QList<CodeRegionEdit> CodeWhitespaceMap::MakeEdits() const
{
    QList<CodeRegionEdit> edits;
    edits.reserve(mRuns.size());
    for (const Run& run : mRuns)
    {
        const QStringView before = mBefore.sliced(run.BeforeStart, run.BeforeEnd - run.BeforeStart);
        const QStringView after = mAfter.sliced(run.AfterStart, run.AfterEnd - run.AfterStart);
        const isize shared = qMin(before.size(), after.size());
        isize prefix = 0;
        while (prefix < shared && before.at(prefix) == after.at(prefix))
        {
            ++prefix;
        }
        isize suffix = 0;
        while (suffix < shared - prefix && before.at(before.size() - suffix - 1) == after.at(after.size() - suffix - 1))
        {
            ++suffix;
        }
        edits.append(CodeRegionEdit
        {
            .Start = run.BeforeStart + static_cast<int32>(prefix),
            .End = run.BeforeEnd - static_cast<int32>(suffix),
            .Inserted = after.sliced(prefix, after.size() - prefix - suffix).toString(),
            .IsPrimary = false,
        });
    }
    return edits;
}
} // namespace ludus::editor
