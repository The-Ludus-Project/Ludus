#pragma once

#include <ludus/foundation/base/types.h>

#include <QList>
#include <QString>
#include <QStringView>

namespace ludus::editor
{
/// Containers nested deeper than this are skipped: their strings are not reported.
inline constexpr foundation::int32 CODE_JSON_MAX_DEPTH = 64;

/// One string value of a JSON text, as asset references in code (code editor M7, CE14) read it.
/// Keys are not values; a value inside an array has the array index as its last path segment.
struct CodeJsonString final
{
    /// RFC 6901 JSON Pointer of the value, such as "/configurations/0/nodes/2/asset".
    QString Pointer;
    /// UTF-16 offset of the first character after the opening quote.
    foundation::int32 Start = 0;
    /// UTF-16 offset of the closing quote, or of the line end when the string is unterminated.
    foundation::int32 End = 0;
    /// The decoded value. An invalid escape keeps its characters as written.
    QString Value;
    /// False while the closing quote is missing, as when the author is still typing it.
    bool IsTerminated = true;
};

/// The string values of `text` in document order, with their JSON Pointers. The scan tolerates
/// the incomplete text of an edit in progress: an unterminated string ends at its line, and a
/// missing comma or bracket does not stop later values from being reported, though their pointers
/// may then be wrong. Strings in containers deeper than CODE_JSON_MAX_DEPTH are skipped.
[[nodiscard]] QList<CodeJsonString> FindCodeJsonStrings(QStringView text);

/// `pointer` without its last segment ("/a/0/b" gives "/a/0"); empty for a top-level value.
[[nodiscard]] QString GetCodeJsonParentPointer(const QString& pointer);

/// Whether `pointer` matches `pattern`, segment by segment, where a "*" segment matches any one
/// segment: "/configurations/*/nodes/*/asset" matches "/configurations/0/nodes/2/asset".
[[nodiscard]] bool IsCodeJsonPointerMatch(QStringView pointer, QStringView pattern);

/// `value` written as the contents of a JSON string: quotation marks, reverse solidi and control
/// characters escaped; everything else as is.
[[nodiscard]] QString EscapeCodeJsonString(const QString& value);
} // namespace ludus::editor
