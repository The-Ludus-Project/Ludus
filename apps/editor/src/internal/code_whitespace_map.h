#pragma once

#include "internal/code_multi_cursor.h"

#include <ludus/foundation/base/types.h>

#include <QList>
#include <QStringView>

namespace ludus::editor
{
/// Maps cursors between two texts that differ only in whitespace, as before and after formatting.
///
/// A position keeps the token it touches or lies in, and its offset inside that token. A clamped
/// character offset would instead land in whichever token the new layout put there. Positions are
/// UTF-16 with LF line breaks, as in QTextDocument. The map borrows both texts.
class CodeWhitespaceMap final
{
public:
    /// Compare the texts in one pass. Returns false and leaves `outMap` unchanged when they
    /// differ in anything but spaces, tabs and line breaks. Equal texts give an identity map.
    [[nodiscard]] static bool Make(QStringView before, QStringView after, CodeWhitespaceMap& outMap);

    /// Map a verified LUSL or Slang layout or its undo. Repeated line comment prefixes and the backslashes
    /// that continue a line move with whitespace. This supports cursor projection only: the formatters
    /// verify prose and code before publication.
    [[nodiscard]] static bool MakeForShader(QStringView before, QStringView after, CodeWhitespaceMap& outMap);

    /// Whether the texts are equal.
    [[nodiscard]] bool IsIdentity() const noexcept;
    /// Map a caret. Between two touching tokens that move apart it stays before a closing brace
    /// and after a word; otherwise it moves with the token that follows it.
    [[nodiscard]] foundation::int32 MapCaret(foundation::int32 position) const;
    /// Map both ends and keep the direction. A selection edge in whitespace moves to the nearest
    /// selected token, or stays at the start of its line.
    [[nodiscard]] CodeSecondaryCursor MapSelection(const CodeSecondaryCursor& selection) const;
    /// The smallest replacements that turn the first text into the second, in document order.
    [[nodiscard]] QList<CodeRegionEdit> MakeEdits() const;

private:
    /// A whole run of whitespace that changed. Either side may be empty.
    struct Run final
    {
        foundation::int32 BeforeStart = 0;
        foundation::int32 BeforeEnd = 0;
        foundation::int32 AfterStart = 0;
        foundation::int32 AfterEnd = 0;
    };

    /// The first run that ends at or after `position`, or the run count.
    [[nodiscard]] foundation::isize findRun(foundation::int32 position) const;
    /// Map a position outside every changed run, given the run after it.
    [[nodiscard]] foundation::int32 shift(foundation::int32 position, foundation::isize next) const;
    [[nodiscard]] foundation::int32 mapInRun(foundation::int32 position, const Run& run) const;
    /// Map the start of a line inside `run` to the start of the matching line.
    [[nodiscard]] foundation::int32 mapLineStart(foundation::int32 position, const Run& run) const;
    [[nodiscard]] bool isLineStart(foundation::int32 position, const Run& run) const;

    QStringView mBefore;
    QStringView mAfter;
    QList<Run> mRuns;
};
} // namespace ludus::editor
